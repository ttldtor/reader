// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "formats/djvu/codec.hpp"

#include <array>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>

namespace {
using namespace reader;
using namespace reader::djvu;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <class Function> void checkError(ErrorCode code, Function function) {
  try {
    function();
  } catch (const ReaderError &error) {
    check(error.code == code, "Wrong IW44 error category");

    return;
  }

  throw std::runtime_error("Expected IW44 decoder error");
}

std::vector<std::uint8_t> header(unsigned width, unsigned height, bool color, unsigned slices = 0) {
  return {0,
          static_cast<std::uint8_t>(slices),
          static_cast<std::uint8_t>(color ? 1 : 0x81),
          2,
          static_cast<std::uint8_t>(width >> 8),
          static_cast<std::uint8_t>(width),
          static_cast<std::uint8_t>(height >> 8),
          static_cast<std::uint8_t>(height),
          0x80};
}

Raster decodeOne(Bytes bytes, Context &context, unsigned subsample = 1) {
  const std::array<Bytes, 1> chunks{bytes};

  return decodeIw44(chunks, context, subsample);
}

void zeroPlanes() {
  for (const auto color : {false, true}) {
    for (const auto width : {1u, 2u, 3u, 31u, 32u, 33u}) {
      for (const auto height : {1u, 2u, 3u, 31u, 32u, 35u}) {
        for (const auto half : {false, true}) {
          auto bytes = header(width, height, color);
          Context context({}, 4 * 1024 * 1024, 1000000, 10000);

          bytes[8] = half ? 0 : 0x80;

          {
            const auto output = decodeOne(bytes, context);

            check(output.width == width && output.height == height, "IW44 source geometry");
            check(output.rgb.size() == width * height * 3, "IW44 RGB24 geometry");
            check(std::all_of(output.rgb.begin(), output.rgb.end(),
                              [color](auto v) {
                                return v == (color ? 128 : 127);
                              }),
                  "Zero wavelet must reconstruct a neutral image");
            check(context.memory.used() >= output.rgb.capacity(),
                  "The owning RGB payload is accounted for while alive");
          }

          check(context.memory.used() == 0, "IW44 output releases its allocation");
        }
      }
    }
  }
}

void arithmeticAndProgression() {
  // On a 1x1 grayscale image only the DC coefficient is eligible in slice 0.
  // A zero arithmetic code selects bucket=1, activation=1, sign=negative.
  // The DC value is -[0x4000 + 0x2000 - 0x800]; normalization saturates to
  // -128, so the inverse-gray convention produces white (255).
  auto white = header(1, 1, false, 1);

  white.insert(white.end(), {0, 0, 0, 0, 0, 0, 0, 0});

  Context whiteContext({}, 65536, 100000, 100);
  const auto output = decodeOne(white, whiteContext);

  check(output.rgb == Vector<std::uint8_t>({255, 255, 255}, &whiteContext.memory), "Hand-derived negative DC fixture");

  for (const auto width : {2u, 3u, 5u, 9u, 17u, 31u}) {
    for (const auto height : {2u, 3u, 5u, 9u, 17u, 31u}) {
      auto dc = header(width, height, false, 1);

      dc.insert(dc.end(), 8, 0);

      Context context({}, 65536, 100000, 1000);
      const auto image = decodeOne(dc, context);

      check(std::all_of(image.rgb.begin(), image.rgb.end(),
                        [](auto v) {
                          return v == 255;
                        }),
            "A single DC coefficient reconstructs a constant block across wavelet borders");
    }
  }

  for (const auto half : {false, true}) {
    auto dc = header(7, 11, true, 1);

    dc[8] = half ? 0 : 0x80;
    dc.insert(dc.end(), 16, 0);

    Context context({}, 65536, 100000, 1000);
    const auto image = decodeOne(dc, context);

    for (std::size_t i = 0; i < image.rgb.size(); i += 3) {
      check(image.rgb[i] == 0 && image.rgb[i + 1] == 128 && image.rgb[i + 2] == 0,
            "Negative DC in all three planes follows the specified YCbCr transform");
    }
  }

  // Code 0x0000 selects the first block's negative DC and skips the next
  // block's DC. The two DC samples interpolate linearly over 32 pixels.
  for (const auto vertical : {false, true}) {
    auto gradient = header(vertical ? 1 : 33, vertical ? 33 : 1, false, 1);

    gradient.insert(gradient.end(), {0, 0, 0, 0, 0, 0});

    Context context({}, 65536, 100000, 1000);
    const auto image = decodeOne(gradient, context);

    for (std::size_t position = 0; position <= 32; ++position) {
      const auto coefficient = -704 * static_cast<int>(32 - position);
      const auto expected = 127 - std::clamp((coefficient + 32) >> 6, -128, 127);
      const auto target = (vertical ? 32 - position : position) * 3;

      check(image.rgb[target] == expected && image.rgb[target + 1] == expected && image.rgb[target + 2] == expected,
            "Two-block DC gradient verifies interpolation and top-down output");
    }
  }

  auto neutral = header(3, 5, false, 1);
  const std::array<std::uint8_t, 2> refinement{1, 9};
  const std::array<Bytes, 2> chunks{neutral, refinement};
  Context progressiveContext({}, 65536, 100000, 100);
  const auto progressive = decodeIw44(chunks, progressiveContext);

  check(std::all_of(progressive.rgb.begin(), progressive.rgb.end(),
                    [](auto v) {
                      return v == 127;
                    }),
        "Synthetic FF tail and empty refinement preserve zero coefficients");

  auto oldHeader = header(1, 1, false);

  oldHeader[3] = 1;
  oldHeader.resize(8);

  Context oldContext({}, 65536, 100000, 100);

  check(decodeOne(oldHeader, oldContext).rgb.front() == 127, "Version 1.1 uses an eight-byte header");
}

void reducedReconstruction() {
  for (const auto subsample : {1u, 2u, 4u, 8u, 16u}) {
    for (const auto color : {false, true}) {
      auto bytes = header(33, 65, color);
      Context context({}, 256 * 1024, 100000, 10000);
      const auto output = decodeOne(bytes, context, subsample);
      const auto width = (33 + subsample - 1) / subsample;
      const auto height = (65 + subsample - 1) / subsample;

      check(output.width == width && output.height == height, "Reduced odd source geometry rounds up");
      check(output.rgb.size() == width * height * 3, "Reduced output owns only its final RGB size");
      check(std::all_of(output.rgb.begin(), output.rgb.end(),
                        [color](auto value) {
                          return value == (color ? 128 : 127);
                        }),
            "Reduced zero planes preserve neutral grayscale and color");
    }

    for (const auto vertical : {false, true}) {
      auto bytes = header(vertical ? 1 : 33, vertical ? 33 : 1, false, 1);

      bytes.insert(bytes.end(), 6, 0);

      Context context({}, 65536, 100000, 1000);
      const auto image = decodeOne(bytes, context, subsample);
      const auto count = (33 + subsample - 1) / subsample;

      for (unsigned index = 0; index < count; ++index) {
        const auto coefficient = -704 * static_cast<int>(32 - index * subsample);
        const auto expected = 127 - std::clamp((coefficient + 32) >> 6, -128, 127);
        const auto target = (vertical ? count - 1 - index : index) * 3;

        check(image.rgb[target] == expected, "Reduced analytic gradient preserves wavelet scale and top-down rows");
      }
    }

    for (const auto half : {false, true}) {
      auto bytes = header(7, 11, true, 1);

      bytes[8] = half ? 0 : 0x80;
      bytes.insert(bytes.end(), 16, 0);

      Context context({}, 65536, 100000, 1000);
      const auto image = decodeOne(bytes, context, subsample);

      for (std::size_t i = 0; i < image.rgb.size(); i += 3) {
        check(image.rgb[i] == 0 && image.rgb[i + 1] == 128 && image.rgb[i + 2] == 0,
              "Reduced full and half chroma share the expected constant YCbCr color");
      }
    }
  }

  auto bytes = header(1024, 1024, true);
  Context reducedContext({}, 8 * 1024 * 1024, 30000000, 2000000);

  {
    const auto image = decodeOne(bytes, reducedContext, 4);

    check(image.width == 256 && image.height == 256, "Large reduced image geometry");
    check(reducedContext.memory.peak() < 8 * 1024 * 1024,
          "Reduced reconstruction avoids full-resolution sample and RGB allocations");
  }

  check(reducedContext.memory.used() == 0, "Reduced decoding releases all buffers");

  Context fullContext({}, 8 * 1024 * 1024, 30000000, 2000000);

  checkError(ErrorCode::LIMIT_EXCEEDED, [&] {
    decodeOne(bytes, fullContext, 1);
  });
  check(fullContext.memory.used() == 0, "Full-resolution budget failure releases planes");

  for (const auto invalidSubsample : {0u, 3u, 32u}) {
    Context context({}, 65536, 100000, 2000000);

    checkError(ErrorCode::INVALID_DOCUMENT, [&] {
      decodeOne(bytes, context, invalidSubsample);
    });
    check(context.memory.peak() == 0, "Invalid reduction is rejected before allocation");
  }
}

void malformedAndLimits() {
  auto bytes = header(2, 3, true);
  auto reject = [&](const std::vector<std::uint8_t> &input) {
    Context context({}, 65536, 100000, 100);

    checkError(ErrorCode::INVALID_DOCUMENT, [&] {
      decodeOne(input, context);
    });
    check(context.memory.used() == 0, "Failed IW44 decoding releases allocations");
  };

  for (std::size_t size = 0; size < 9; ++size) {
    reject(std::vector<std::uint8_t>(bytes.begin(), bytes.begin() + size));
  }

  auto invalidVersion = bytes;

  invalidVersion[2] = 2;
  reject(invalidVersion);
  invalidVersion = bytes;
  invalidVersion[3] = 3;
  reject(invalidVersion);
  invalidVersion = bytes;
  invalidVersion[0] = 1;
  reject(invalidVersion);

  const std::array<Bytes, 2> duplicate{bytes, bytes};
  Context duplicateContext({}, 65536, 100000, 100);

  checkError(ErrorCode::INVALID_DOCUMENT, [&] {
    decodeIw44(duplicate, duplicateContext);
  });
  check(duplicateContext.memory.used() == 0, "Serial failure releases all planes");

  Context pixelContext({}, 65536, 100000, 5);

  checkError(ErrorCode::LIMIT_EXCEEDED, [&] {
    decodeOne(bytes, pixelContext);
  });
  check(pixelContext.memory.peak() == 0, "Pixel limit precedes plane allocation");

  Context memoryContext({}, 1024, 100000, 100);

  checkError(ErrorCode::LIMIT_EXCEEDED, [&] {
    decodeOne(bytes, memoryContext);
  });
  check(memoryContext.memory.used() == 0, "Memory-limit failure releases allocations");

  Context workContext({}, 65536, 3, 100);

  checkError(ErrorCode::LIMIT_EXCEEDED, [&] {
    decodeOne(bytes, workContext);
  });
  check(workContext.memory.used() == 0, "Work-limit failure releases all decoder allocations");

  std::stop_source stop;

  stop.request_stop();

  Context cancelledContext(stop.get_token(), 65536, 100000, 100);

  checkError(ErrorCode::IO_ERROR, [&] {
    decodeOne(bytes, cancelledContext);
  });
  check(cancelledContext.memory.peak() == 0, "Cancellation precedes allocation");
}

void boundedEntropyInputs() {
  std::mt19937 random(0x49573434);

  for (unsigned trial = 0; trial < 300; ++trial) {
    auto bytes = header(static_cast<unsigned>(1 + random() % 35), static_cast<unsigned>(1 + random() % 35),
                        (random() & 1) != 0, static_cast<unsigned>(random() % 160));

    bytes[8] = static_cast<std::uint8_t>(random());

    for (unsigned i = 0; i < 80; ++i) {
      bytes.push_back(static_cast<std::uint8_t>(random()));
    }

    Context context({}, 1024 * 1024, 2000000, 2000);

    try {
      const auto output = decodeOne(bytes, context);

      check(output.rgb.size() == output.width * output.height * 3, "Fuzzed output preserves RGB geometry");
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::LIMIT_EXCEEDED || error.code == ErrorCode::INVALID_DOCUMENT,
            "Bounded entropy input has a typed decoding failure");
    }

    check(context.memory.used() == 0, "Entropy decoding releases all owned buffers");
  }
}
} // namespace

int main() {
  try {
    zeroPlanes();
    arithmeticAndProgression();
    reducedReconstruction();
    malformedAndLimits();
    boundedEntropyInputs();
    std::cout << "IW44 focused tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
