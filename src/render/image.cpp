// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include <reader/image.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <cmath>
#include <limits>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_FAILURE_USERMSG
#include <stb_image.h>

namespace reader {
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

ImageStore::ImageStore(std::shared_ptr<const Document> document, Limits limits)
    : document_(std::move(document)), limits_(limits) {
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

  if (!stbi_info_from_memory(encoded.data(), static_cast<int>(encoded.size()), &width, &height, &channels)) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Unsupported or invalid image: " + std::string(key));
  }

  PixelSize result{width, height};

  if (pixelCount(result) > limits_.maxImagePixels) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Decoded image exceeds the pixel limit");
  }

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
  std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> rgba(
    stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()), &width, &height, &channels, 4),
    stbi_image_free);

  if (!rgba || PixelSize{width, height} != dimensions) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Image decode failed: " + std::string(key));
  }

  auto result = std::make_shared<RgbImage>();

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

  if (retained_ + result->pixels.size() > MAX_CACHE_BYTES) {
    cache_.clear();
    retained_ = 0;
  }

  if (result->pixels.size() <= MAX_CACHE_BYTES) {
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
