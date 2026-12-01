// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/image.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "image_allocation_fixture.hpp"

using namespace reader;

namespace {
void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

int readNumber(const std::string &text, std::size_t &offset) {
  int value = 0;
  check(offset < text.size() && text[offset] >= '0' && text[offset] <= '9', "Expected SIXEL number");

  while (offset < text.size() && text[offset] >= '0' && text[offset] <= '9') {
    value = value * 10 + (text[offset++] - '0');
  }

  return value;
}

void checkSixel(const RgbImage &image) {
  const auto encoded = encodeSixel(image);

  constexpr std::string_view HEADER = "\x1bP0;1;0q\"1;1;";
  std::size_t offset = HEADER.size();
  check(encoded.starts_with(HEADER), "SIXEL header");
  check(readNumber(encoded, offset) == image.size.width && encoded[offset++] == ';' &&
          readNumber(encoded, offset) == image.size.height,
        "SIXEL geometry");

  for (int color = 0; color < 256; ++color) {
    check(encoded[offset++] == '#' && readNumber(encoded, offset) == color && encoded[offset++] == ';' &&
            readNumber(encoded, offset) == 2 && encoded[offset++] == ';',
          "SIXEL palette prefix");
    check(readNumber(encoded, offset) == ((color >> 5) & 7) * 100 / 7 && encoded[offset++] == ';', "SIXEL palette red");
    check(readNumber(encoded, offset) == ((color >> 2) & 7) * 100 / 7 && encoded[offset++] == ';',
          "SIXEL palette green");
    check(readNumber(encoded, offset) == (color & 3) * 100 / 3, "SIXEL palette blue");
  }

  std::vector<int> pixels(static_cast<std::size_t>(image.size.width) * image.size.height, -1);
  int x = 0;
  int y = 0;
  int color = -1;

  const auto draw = [&](int mask, int count) {
    check(mask >= 0 && mask <= 63 && count > 0, "Invalid SIXEL run");
    for (int index = 0; index < count; ++index, ++x) {
      for (int bit = 0; bit < 6; ++bit) {
        if (!(mask & (1 << bit)))
          continue;
        check(x < image.size.width && y + bit < image.size.height && color >= 0, "SIXEL pixel bounds");

        auto &pixel = pixels[static_cast<std::size_t>(y + bit) * image.size.width + x];

        check(pixel == -1, "Overlapping SIXEL pixels");
        pixel = color;
      }
    }
  };

  while (offset < encoded.size() - 2) {
    const char symbol = encoded[offset++];
    if (symbol == '#') {
      color = readNumber(encoded, offset);
      check(color >= 0 && color < 256, "SIXEL color index");
    } else if (symbol == '$') {
      x = 0;
    } else if (symbol == '-') {
      x = 0;
      y += 6;
    } else if (symbol == '!') {
      const int count = readNumber(encoded, offset);
      check(offset < encoded.size() - 2, "Missing SIXEL run value");
      draw(encoded[offset++] - '?', count);
    } else {
      check(symbol >= '?' && symbol <= '~', "Invalid SIXEL symbol");
      draw(symbol - '?', 1);
    }
  }

  check(encoded.substr(offset) == "\x1b\\", "SIXEL terminator");
  for (std::size_t pixel = 0; pixel < pixels.size(); ++pixel) {
    const int expected =
      (image.pixels[pixel * 3] & 224) | ((image.pixels[pixel * 3 + 1] & 224) >> 3) | (image.pixels[pixel * 3 + 2] >> 6);
    check(pixels[pixel] == expected, "SIXEL decoded pixel mismatch");
  }

  bool rejected = false;
  try {
    encodeSixel(image, encoded.size() - 1);
  } catch (const ReaderError &error) {
    rejected = error.code == ErrorCode::LIMIT_EXCEEDED;
  }
  check(rejected, "SIXEL byte limit not enforced");
  check(encodeSixel(image, encoded.size()) == encoded, "SIXEL exact byte limit rejected");
}

void testSixel() {
  std::mt19937 generator(123);
  for (int height : {1, 5, 6, 7, 12, 13}) {
    for (int width : {1, 3, 4, 17, 257}) {
      RgbImage image{{width, height}, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 3)};
      for (auto &value : image.pixels)
        value = static_cast<std::uint8_t>(generator());
      checkSixel(image);
      std::fill(image.pixels.begin(), image.pixels.end(), std::uint8_t{255});
      checkSixel(image);
    }
  }
}

void testDecodeAndCrop() {
  auto document = std::make_shared<Document>();
  // Uncompressed 32-bit TGA, top-left origin, with transparent, half-alpha and opaque pixels.
  document->resources["alpha"].bytes = {0, 0,  2,    0, 0, 0, 0, 0, 0, 0,   0,   0,  3,  0,  1,
                                        0, 32, 0x28, 0, 0, 0, 0, 0, 0, 255, 128, 30, 20, 10, 255};
  ImageStore store(document);

  auto decoded = store.decode("alpha");

  check(decoded->size == PixelSize{3, 1}, "Decoded dimensions");
  check(decoded->pixels == std::vector<std::uint8_t>({255, 255, 255, 255, 127, 127, 10, 20, 30}),
        "Alpha composite on white");
  check(scaleCrop(*decoded, {3, 1}, 0, 1).pixels == decoded->pixels, "Identity crop");

  RgbImage source{{1, 2}, {0, 20, 40, 200, 220, 240}};

  auto crop = scaleCrop(source, {2, 4}, 1, 2);

  check(crop.size == PixelSize{2, 2}, "Scaled crop dimensions");
  check(crop.pixels == std::vector<std::uint8_t>({50, 70, 90, 50, 70, 90, 150, 170, 190, 150, 170, 190}),
        "Scaled vertical crop pixels");

  bool rejected = false;
  try {
    scaleCrop(*decoded, {0, 1}, 0, 1);
  } catch (const ReaderError &) {
    rejected = true;
  }
  check(rejected, "Invalid crop geometry accepted");

  Limits limits;
  limits.maxImagePixels = 2;
  ImageStore capped(document, limits);
  rejected = false;
  try {
    capped.decode("alpha");
  } catch (const ReaderError &error) {
    rejected = error.code == ErrorCode::LIMIT_EXCEEDED;
  }
  check(rejected, "Image pixel limit not enforced");

  auto budgetResult = portals::SourceBudget::create({.maxBytes = 64 * 1024});

  check(budgetResult.has_value(), "Image test budget creation");
  auto budget = *budgetResult;
  const auto baseline = budget->usage().bytes;
  std::shared_ptr<const RgbImage> pin;

  {
    ImageStore accounted(document, {}, budget);

    pin = accounted.decode("alpha");
    check(pin->pixels == decoded->pixels, "Budgeted decode changed alpha compositing");
    check(budget->usage().bytes == baseline + 4096 + pin->pixels.size(),
          "Only final RGB storage and its owner may remain after decoder scratch retires");
  }
  check(budget->usage().bytes > baseline, "Store destruction released a still-pinned RGB owner");
  auto alias = pin;

  pin.reset();
  check(budget->usage().bytes > baseline, "An RGB alias must retain its credit");
  alias.reset();
  check(budget->usage().bytes == baseline, "Final RGB release leaked a shared-root reservation");

  for (const auto cap : {std::size_t{4097}, std::size_t{8192}}) {
    auto limitedResult = portals::SourceBudget::create({.maxBytes = cap});

    check(limitedResult.has_value(), "Limited image budget creation");
    auto limited = *limitedResult;
    const auto initial = limited->usage().bytes;
    ImageStore denied(document, {}, limited);

    rejected = false;
    try {
      denied.decode("alpha");
    } catch (const ReaderError &error) {
      rejected = error.code == ErrorCode::LIMIT_EXCEEDED;
    }
    check(rejected, "Decoder/RGB overlap must reject insufficient aggregate capacity");
    check(limited->usage().bytes == initial, "Rejected decode leaked intermediate reservations");
  }
  check(store.decode("alpha")->pixels == decoded->pixels, "A failed scoped budget leaked into a later decode");

  ImageStore allocationFailure(document, {}, budget);
  reader_test::failStbiMalloc = true;
  bool noMemory{};

  try {
    allocationFailure.decode("alpha");
  } catch (const std::bad_alloc &) {
    noMemory = true;
  }
  reader_test::failStbiMalloc = false;
  check(noMemory, "A C allocator failure must remain allocation failure, not invalid image");
  check(budget->usage().bytes == baseline, "C allocator failure leaked admission");
  check(allocationFailure.decode("alpha")->pixels == decoded->pixels,
        "Decoder did not recover after allocation failure");
}
} // namespace

int main() {
  try {
    testSixel();
    testDecodeAndCrop();
    std::cout << "Image tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
