// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include <reader/image.hpp>
#include "scan_jpeg.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace {
thread_local std::shared_ptr<portals::SourceBudget> decoderBudget;
thread_local std::optional<portals::SourceError> *decoderAdmissionFailed{};
thread_local bool *decoderAllocationFailed{};

#ifndef READER_STBI_ALLOCATE
#  define READER_STBI_ALLOCATE std::malloc
#endif

struct alignas(std::max_align_t) DecoderAllocation {
  portals::SourceCredit credit;
  std::size_t size{};
};

void *decoderAllocate(std::size_t size) noexcept {
  if (size > std::numeric_limits<std::size_t>::max() - sizeof(DecoderAllocation)) {
    if (decoderAllocationFailed)
      *decoderAllocationFailed = true;

    return nullptr;
  }

  try {
    portals::SourceCredit credit;

    if (decoderBudget) {
      auto admitted = decoderBudget->reserve({.bytes = size + sizeof(DecoderAllocation)});

      if (!admitted) {
        if (decoderAdmissionFailed)
          *decoderAdmissionFailed = admitted.error();

        return nullptr;
      }
      credit = std::move(*admitted);
    }
    auto *storage = READER_STBI_ALLOCATE(size + sizeof(DecoderAllocation));

    if (!storage) {
      if (decoderAllocationFailed)
        *decoderAllocationFailed = true;

      return nullptr;
    }

    auto *allocation = ::new (storage) DecoderAllocation{std::move(credit), size};

    return allocation + 1;
  } catch (...) {
    if (decoderAllocationFailed)
      *decoderAllocationFailed = true;

    return nullptr;
  }
}

void decoderFree(void *pointer) noexcept {
  if (!pointer)
    return;

  auto *allocation = static_cast<DecoderAllocation *>(pointer) - 1;
  auto credit = std::move(allocation->credit);

  allocation->~DecoderAllocation();
  std::free(allocation);
  // The backing storage is gone before its credit returns to the shared root.
}

void *decoderReallocate(void *pointer, std::size_t size) noexcept {
  if (!pointer)
    return decoderAllocate(size);

  if (!size) {
    decoderFree(pointer);

    return nullptr;
  }
  auto *replacement = decoderAllocate(size);

  if (!replacement)
    return nullptr;

  const auto *previous = static_cast<DecoderAllocation *>(pointer) - 1;

  std::memcpy(replacement, pointer, std::min(size, previous->size));
  decoderFree(pointer);

  return replacement;
}

class DecoderBudgetScope {
public:
  explicit DecoderBudgetScope(std::shared_ptr<portals::SourceBudget> budget)
      : previous_(std::exchange(decoderBudget, std::move(budget))),
        previousFailure_(std::exchange(decoderAdmissionFailed, &failed_)),
        previousAllocationFailure_(std::exchange(decoderAllocationFailed, &allocationFailed_)) {
  }

  ~DecoderBudgetScope() {
    decoderBudget = std::move(previous_);
    decoderAdmissionFailed = previousFailure_;
    decoderAllocationFailed = previousAllocationFailure_;
  }

  bool allocationFailed() const noexcept {
    return allocationFailed_;
  }

  bool failed() const noexcept {
    return failed_.has_value();
  }

  portals::SourceError error() const noexcept {
    return failed_.value_or(portals::SourceError::WOULD_BLOCK);
  }

private:
  std::shared_ptr<portals::SourceBudget> previous_;
  std::optional<portals::SourceError> *previousFailure_{};
  bool *previousAllocationFailure_{};
  std::optional<portals::SourceError> failed_;
  bool allocationFailed_{};
};
} // namespace

#define STBI_MALLOC(size) decoderAllocate(size)
#define STBI_REALLOC(pointer, size) decoderReallocate(pointer, size)
#define STBI_FREE(pointer) decoderFree(pointer)

#define STB_IMAGE_IMPLEMENTATION
#define STBI_FAILURE_USERMSG
#include <stb_image.h>

namespace reader {
namespace {
// stb's public conversion to four output channels produces RGBA. PDF
// instead needs the original black plane and applies Decode before RGB
// conversion. Keep the four-plane adapter next to the pinned implementation.
std::vector<std::uint8_t> jpegInks(std::span<const std::uint8_t> data, std::size_t width, std::size_t height,
                                   std::stop_token stop, const DecoderBudgetScope &scope) {
  stbi__context input{};
  const auto start = [&] {
    stbi__start_mem(&input, data.data(), static_cast<int>(data.size()));
    auto decoder = std::make_unique<stbi__jpeg>();
    decoder->s = &input;
    stbi__setup_jpeg(decoder.get());

    return decoder;
  };
  const auto check = [&](bool ok) {
    if (scope.allocationFailed()) {
      throw std::bad_alloc();
    }
    if (stop.stop_requested()) {
      throw ReaderError(ErrorCode::IO_ERROR, "PDF JPEG decoding cancelled");
    }
    if (!ok || input.img_x != width || input.img_y != height || input.img_n != 4) {
      throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid four-component PDF JPEG");
    }
  };

  // Header-only parsing performs no plane allocation. Validate the actual
  // component count before decoding, as the public info call reports RGB.
  {
    auto header = start();
    check(stbi__decode_jpeg_header(header.get(), STBI__SCAN_header) != 0);
  }

  auto decoder = start();
  input.img_n = 0;
  struct Planes {
    stbi__jpeg *decoder;
    ~Planes() {
      stbi__cleanup_jpeg(decoder);
    }
  } planes{decoder.get()};

  check(stbi__decode_jpeg_image(decoder.get()) != 0);
  const bool ycck = decoder->app14_color_transform == 2;
  if (!ycck && decoder->app14_color_transform > 0) {
    throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "Unknown four-channel JPEG transform");
  }

  std::vector<std::uint8_t> result(width * height * 4);
  std::array<std::vector<std::uint8_t>, 4> rows;
  for (auto &row : rows) {
    row.resize(width);
  }
  for (std::size_t y = 0; y < height; ++y) {
    check(true);
    for (unsigned c = 0; c < 4; ++c) {
      const auto &plane = decoder->img_comp[c];
      const auto sx = static_cast<std::size_t>(decoder->img_h_max / plane.h);
      const auto sy = static_cast<std::size_t>(decoder->img_v_max / plane.v);
      const auto *line = plane.data + (y / sy) * plane.w2;
      for (std::size_t x = 0; x < width; ++x) {
        rows[c][x] = line[x / sx];
      }
    }

    auto *row = result.data() + y * width * 4;
    if (ycck) {
      decoder->YCbCr_to_RGB_kernel(row, rows[0].data(), rows[1].data(), rows[2].data(), static_cast<int>(width), 4);
    }
    for (std::size_t x = 0; x < width; ++x) {
      for (unsigned c = 0; c < 3; ++c) {
        row[x * 4 + c] = ycck ? static_cast<std::uint8_t>(255 - row[x * 4 + c]) : rows[c][x];
      }
      row[x * 4 + 3] = rows[3][x];
    }
  }

  return result;
}
} // namespace

std::vector<std::uint8_t> decodeScanJpeg(std::span<const std::uint8_t> data, std::size_t width, std::size_t height,
                                         unsigned components, std::stop_token stop) {
  constexpr std::size_t MAX_SAMPLES = 64 * 1024 * 1024;

  if ((components != 1 && components != 3 && components != 4) || !width || !height || width > MAX_SAMPLES / components / height ||
      data.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) || data.size() < 3 ||
      data[0] != 0xff || data[1] != 0xd8 || data[2] != 0xff) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid PDF JPEG dimensions or header");
  }

  const auto length = static_cast<int>(data.size());
  int x{}, y{}, channels{};
  const auto matches = [&] {
    return x == static_cast<int>(width) && y == static_cast<int>(height) && channels == static_cast<int>(components);
  };
  DecoderBudgetScope scope({});
  if (components == 4) {
    return jpegInks(data, width, height, stop, scope);
  }

  const auto check = [&](bool success) {
    if (scope.allocationFailed()) {
      throw std::bad_alloc();
    }

    if (stop.stop_requested()) {
      throw ReaderError(ErrorCode::IO_ERROR, "PDF JPEG decoding cancelled");
    }

    if (!success || !matches()) {
      throw ReaderError(ErrorCode::INVALID_IMAGE, "PDF JPEG does not match its image dictionary");
    }
  };

  check(stbi_info_from_memory(data.data(), length, &x, &y, &channels) != 0);
  std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
    stbi_load_from_memory(data.data(), length, &x, &y, &channels, static_cast<int>(components)), stbi_image_free);
  check(pixels != nullptr);

  return {pixels.get(), pixels.get() + width * height * components};
}

namespace {
constexpr std::size_t MAX_CACHE_BYTES = 64 * 1024 * 1024;
constexpr std::size_t MAX_CROP_PIXELS = 16 * 1024 * 1024;

std::size_t pixelCount(PixelSize size) {
  if (size.width <= 0 || size.height <= 0) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid image dimensions");
  }

  const auto width = static_cast<std::size_t>(size.width);
  const auto height = static_cast<std::size_t>(size.height);

  if (width > std::numeric_limits<std::size_t>::max() / height / 3) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Image dimension multiplication overflow");
  }

  return width * height;
}

const Resource &resource(const Document &document, std::string_view key) {
  const auto found = document.resources.find(std::string(key));

  if (found == document.resources.end()) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Missing image resource: " + std::string(key));
  }

  return found->second;
}
} // namespace

ImageStore::ImageStore(std::shared_ptr<const Document> document, Limits limits,
                       std::shared_ptr<portals::SourceBudget> budget)
    : document_(std::move(document)), limits_(limits), budget_(std::move(budget)) {
  if (!document_) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Image store requires a book");
  }
}

PixelSize ImageStore::size(std::string_view key) {
  if (const auto found = sizes_.find(std::string(key)); found != sizes_.end()) {
    return found->second;
  }

  const auto &encoded = resource(*document_, key).bytes;

  if (encoded.empty() || encoded.size() > limits_.maxImageBytes || encoded.size() > INT_MAX) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Image payload is empty or exceeds its byte limit");
  }

  int width{}, height{}, channels{};
  DecoderBudgetScope admission(budget_);

  if (!stbi_info_from_memory(encoded.data(), static_cast<int>(encoded.size()), &width, &height, &channels)) {
    if (admission.allocationFailed())
      throw std::bad_alloc();

    if (admission.failed())
      throw ImageBudgetError(admission.error());

    throw ReaderError(ErrorCode::INVALID_IMAGE, "Unsupported or invalid image: " + std::string(key));
  }

  PixelSize result{width, height};

  if (pixelCount(result) > limits_.maxImagePixels) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Decoded image exceeds the pixel limit");
  }

  if (!budget_)
    sizes_.emplace(key, result);

  return result;
}

std::shared_ptr<const RgbImage> ImageStore::decode(std::string_view key) {
  if (const auto found = cache_.find(std::string(key)); found != cache_.end()) {
    return found->second;
  }

  const auto dimensions = size(key);
  const auto &encoded = resource(*document_, key).bytes;

  int width{}, height{}, channels{};
  DecoderBudgetScope admission(budget_);
  std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> rgba(
    stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()), &width, &height, &channels, 4),
    stbi_image_free);

  if (!rgba || PixelSize{width, height} != dimensions) {
    if (admission.allocationFailed())
      throw std::bad_alloc();

    if (admission.failed())
      throw ImageBudgetError(admission.error());

    throw ReaderError(ErrorCode::INVALID_IMAGE, "Image decode failed: " + std::string(key));
  }

  struct ImageOwner {
    portals::SourceCredit credit;
    RgbImage image;
  };

  portals::SourceCredit credit;

  if (budget_) {
    constexpr std::size_t OWNER_ALLOWANCE = 4096;
    auto admitted = budget_->reserve({.bytes = pixelCount(dimensions) * 3 + OWNER_ALLOWANCE});

    if (!admitted)
      throw ImageBudgetError(admitted.error());

    credit = std::move(*admitted);
  }
  auto owner = std::make_shared<ImageOwner>(std::move(credit));
  auto result = std::shared_ptr<RgbImage>(owner, &owner->image);

  result->size = dimensions;
  result->pixels.resize(pixelCount(dimensions) * 3);

  for (std::size_t pixel = 0; pixel < result->pixels.size() / 3; ++pixel) {
    const auto alpha = rgba.get()[pixel * 4 + 3];

    for (std::size_t channel = 0; channel < 3; ++channel) {
      const auto value = rgba.get()[pixel * 4 + channel];

      result->pixels[pixel * 3 + channel] =
        static_cast<std::uint8_t>((value * alpha + 255 * (255 - alpha) + 127) / 255);
    }
  }

  if (!budget_ && retained_ + result->pixels.size() > MAX_CACHE_BYTES) {
    cache_.clear();
    retained_ = 0;
  }

  if (!budget_ && result->pixels.size() <= MAX_CACHE_BYTES) {
    cache_.emplace(key, result);
    retained_ += result->pixels.size();
  }

  return result;
}

RgbImage scaleCrop(const RgbImage &source, PixelSize target, int firstY, int height) {
  return scaleCrop(source, target, 0, firstY, {target.width, height});
}

RgbImage scaleCrop(const RgbImage &source, PixelSize target, int firstX, int firstY, PixelSize crop) {
  if (source.pixels.size() != pixelCount(source.size) * 3 || firstX < 0 || firstY < 0 || target.width <= 0 ||
      target.height <= 0 || firstX > target.width || firstY > target.height || crop.width > target.width - firstX ||
      crop.height > target.height - firstY || pixelCount(crop) > MAX_CROP_PIXELS) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid scaled image crop");
  }

  RgbImage result{crop, std::vector<std::uint8_t>(pixelCount(crop) * 3)};

  for (int y = 0; y < crop.height; ++y) {
    const auto sy = std::clamp((firstY + y + 0.5) * source.size.height / target.height - 0.5, 0.0,
                               static_cast<double>(source.size.height - 1));

    const auto y0 = static_cast<int>(sy);
    const auto y1 = std::min(y0 + 1, source.size.height - 1);
    const auto fy = sy - y0;

    for (int x = 0; x < crop.width; ++x) {
      const auto sx = std::clamp((firstX + x + 0.5) * source.size.width / target.width - 0.5, 0.0,
                                 static_cast<double>(source.size.width - 1));

      const auto x0 = static_cast<int>(sx);
      const auto x1 = std::min(x0 + 1, source.size.width - 1);
      const auto fx = sx - x0;

      for (std::size_t channel = 0; channel < 3; ++channel) {
        const auto at = [&](int px, int py) {
          return source.pixels[(static_cast<std::size_t>(py) * source.size.width + px) * 3 + channel];
        };

        const auto above = at(x0, y0) * (1 - fx) + at(x1, y0) * fx;
        const auto below = at(x0, y1) * (1 - fx) + at(x1, y1) * fx;

        result.pixels[(static_cast<std::size_t>(y) * crop.width + x) * 3 + channel] =
          static_cast<std::uint8_t>(std::lround(above * (1 - fy) + below * fy));
      }
    }
  }

  return result;
}

std::string encodeSixel(const RgbImage &image, std::size_t maxBytes) {
  const auto count = pixelCount(image.size);

  if (count > MAX_CROP_PIXELS || image.pixels.size() != count * 3 || image.size.width > 4096) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid SIXEL input");
  }

  std::string out;
  const auto append = [&](std::string_view bytes) {
    if (bytes.size() > maxBytes - std::min(out.size(), maxBytes)) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "SIXEL frame exceeds its output byte limit");
    }

    out.append(bytes);
  };

  const auto number = [&](int value) {
    std::array<char, 12> digits{};
    const auto converted = std::to_chars(digits.data(), digits.data() + digits.size(), value);

    append({digits.data(), static_cast<std::size_t>(converted.ptr - digits.data())});
  };

  const auto emit = [&](char value, int length) {
    if (length >= 4) {
      append("!");
      number(length);
      append({&value, 1});
    } else {
      for (int i = 0; i < length; ++i) {
        append({&value, 1});
      }
    }
  };

  append("\x1bP0;1;0q\"1;1;");
  number(image.size.width);
  append(";");
  number(image.size.height);

  for (int color = 0; color < 256; ++color) {
    append("#");
    number(color);
    append(";2;");
    number(((color >> 5) & 7) * 100 / 7);
    append(";");
    number(((color >> 2) & 7) * 100 / 7);
    append(";");
    number((color & 3) * 100 / 3);
  }

  struct Node {
    int x;
    int next;
    std::uint8_t mask;
  };

  std::vector<Node> nodes;
  nodes.reserve(static_cast<std::size_t>(image.size.width) * 6);
  std::array<int, 256> heads{}, tails{};

  for (int top = 0; top < image.size.height; top += 6) {
    heads.fill(-1);
    tails.fill(-1);
    nodes.clear();

    for (int x = 0; x < image.size.width; ++x) {
      for (int bit = 0; bit < std::min(6, image.size.height - top); ++bit) {
        const auto offset = (static_cast<std::size_t>(top + bit) * image.size.width + x) * 3;
        const auto color =
          (image.pixels[offset] & 224) | ((image.pixels[offset + 1] & 224) >> 3) | (image.pixels[offset + 2] >> 6);

        auto &tail = tails[color];

        if (tail >= 0 && nodes[tail].x == x) {
          nodes[tail].mask |= static_cast<std::uint8_t>(1u << bit);
        } else {
          const auto index = static_cast<int>(nodes.size());

          nodes.push_back({x, -1, static_cast<std::uint8_t>(1u << bit)});

          if (tail < 0) {
            heads[color] = index;
          } else {
            nodes[tail].next = index;
          }

          tail = index;
        }
      }
    }

    bool first = true;

    for (int color = 0; color < 256; ++color) {
      if (heads[color] < 0) {
        continue;
      }

      if (!first) {
        append("$");
      }
      first = false;
      append("#");
      number(color);
      char previous{};
      int length{}, cursor{};

      const auto push = [&](char value, int repeat) {
        if (!repeat) {
          return;
        }
        if (value != previous) {
          emit(previous, length);
          previous = value;
          length = 0;
        }
        length += repeat;
      };

      for (auto index = heads[color]; index >= 0; index = nodes[index].next) {
        const auto &node = nodes[index];

        push('?', node.x - cursor);
        push(static_cast<char>('?' + node.mask), 1);
        cursor = node.x + 1;
      }

      emit(previous, length);
    }

    if (top + 6 < image.size.height) {
      append("-");
    }
  }

  append("\x1b\\");

  return out;
}
} // namespace reader
