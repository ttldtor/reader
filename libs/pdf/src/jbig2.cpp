// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "jbig2.hpp"
#include "jbig2_arithmetic.hpp"

namespace reader_pdf::detail {
namespace jbig2 {
class Input {
  std::span<const std::uint8_t> bytes_;
  std::size_t position_{};

public:
  explicit Input(std::span<const std::uint8_t> bytes) : bytes_(bytes) {
  }

  bool empty() const {
    return position_ == bytes_.size();
  }

  std::uint32_t integer(unsigned length) {
    const auto bytes = take(length);
    std::uint32_t value{};
    for (const auto byte : bytes) {
      value = (value << 8) | byte;
    }
    return value;
  }

  std::span<const std::uint8_t> take(std::size_t length) {
    if (length > bytes_.size() - position_) {
      fail(ErrorCode::INVALID, "Truncated JBIG2 segment");
    }
    auto result = bytes_.subspan(position_, length);
    position_ += length;
    return result;
  }

  std::span<const std::uint8_t> rest() {
    return take(bytes_.size() - position_);
  }
};

struct Bitmap {
  std::size_t width{}, height{};
  std::vector<std::uint8_t> pixels;

  Bitmap(std::size_t w, std::size_t h, Budget &budget) : width(w), height(h) {
    const auto count = byteCount(w, h, 1, budget.limits.maxDecodedBytes);
    budget.allocate(count);
    pixels.resize(count);
  }

  unsigned pixel(std::int64_t x, std::int64_t y) const {
    return x >= 0 && y >= 0 && std::uint64_t(x) < width && std::uint64_t(y) < height
             ? pixels[std::size_t(y) * width + std::size_t(x)]
             : 0;
  }
};

// T.88 Figures 3-6, ordered left to right from the oldest row.
struct Offset {
  int x, y;
};

std::vector<Offset> templatePixels(unsigned pattern, std::span<const Offset> adaptive) {
  std::vector<Offset> result;
  if (pattern == 0) {
    result = {{-1, -2}, {0, -2}, {1, -2}, {-2, -1}, {-1, -1}, {0, -1},
              {1, -1},  {2, -1}, {-4, 0}, {-3, 0},  {-2, 0},  {-1, 0}};
  } else if (pattern == 1) {
    result = {{-1, -2}, {0, -2}, {1, -2}, {2, -2}, {-2, -1}, {-1, -1},
              {0, -1},  {1, -1}, {2, -1}, {-3, 0}, {-2, 0},  {-1, 0}};
  } else if (pattern == 2) {
    result = {{-1, -2}, {0, -2}, {1, -2}, {-2, -1}, {-1, -1}, {0, -1}, {1, -1}, {-2, 0}, {-1, 0}};
  } else {
    result = {{-3, -1}, {-2, -1}, {-1, -1}, {0, -1}, {1, -1}, {-4, 0}, {-3, 0}, {-2, 0}, {-1, 0}};
  }
  for (const auto offset : adaptive) {
    if (offset.y > 0 || (offset.y == 0 && offset.x >= 0)) {
      fail(ErrorCode::INVALID, "Noncausal JBIG2 adaptive template");
    }
    result.push_back(offset);
  }
  std::sort(result.begin(), result.end(), [](const auto a, const auto b) {
    return a.y < b.y || (a.y == b.y && a.x < b.x);
  });
  return result;
}

Bitmap generic(Input &input, std::size_t width, std::size_t height, Budget &budget) {
  const auto flags = input.integer(1);
  if (flags & 0xe1) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 generic region flags");
  }
  const auto pattern = (flags >> 1) & 3;
  const bool predict = (flags & 8) != 0;
  std::array<Offset, 4> adaptive;
  const auto count = pattern == 0 ? 4u : 1u;
  for (unsigned n = 0; n < count; ++n) {
    adaptive[n] = {static_cast<std::int8_t>(input.integer(1)), static_cast<std::int8_t>(input.integer(1))};
  }
  const auto offsets = templatePixels(pattern, std::span(adaptive).first(count));
  budget.allocate(std::size_t{1} << offsets.size());
  std::vector<std::uint8_t> contexts(std::size_t{1} << offsets.size());
  Arithmetic arithmetic(input.rest(), budget);
  Bitmap image(width, height, budget);
  constexpr std::size_t TYPICAL[] = {0x9b25, 0x795, 0xe5, 0x195};
  bool typical{};
  for (std::size_t y = 0; y < height; ++y) {
    budget.charge(width);
    if (predict) {
      typical ^= arithmetic.bit(contexts[TYPICAL[pattern]]);
    }
    if (typical) {
      if (y) {
        std::copy_n(image.pixels.begin() + (y - 1) * width, width, image.pixels.begin() + y * width);
      }
      continue;
    }
    for (std::size_t x = 0; x < width; ++x) {
      std::size_t context{};
      for (const auto offset : offsets) {
        context = (context << 1) | image.pixel(std::int64_t(x) + offset.x, std::int64_t(y) + offset.y);
      }
      image.pixels[y * width + x] = arithmetic.bit(contexts[context]);
    }
  }
  return image;
}

void combine(Bitmap &page, const Bitmap &region, std::uint32_t x, std::uint32_t y, unsigned operation, Budget &budget) {
  if (operation > 4) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 combination operator");
  }
  if (x >= page.width || y >= page.height) {
    return;
  }
  const auto w = std::min(region.width, page.width - x);
  const auto h = std::min(region.height, page.height - y);
  for (std::size_t row = 0; row < h; ++row) {
    budget.charge(w);
    for (std::size_t col = 0; col < w; ++col) {
      auto &target = page.pixels[(y + row) * page.width + x + col];
      const auto source = region.pixels[row * region.width + col];
      switch (operation) {
      case 0:
        target |= source;
        break;
      case 1:
        target &= source;
        break;
      case 2:
        target ^= source;
        break;
      case 3:
        target = static_cast<std::uint8_t>(!(target ^ source));
        break;
      case 4:
        target = source;
        break;
      }
    }
  }
}

struct Segment {
  std::uint32_t number{}, page{};
  unsigned type{};
  std::vector<std::uint32_t> references;
  std::span<const std::uint8_t> bytes;
};

Segment segment(Input &input, Budget &budget) {
  budget.value();
  Segment out;
  out.number = input.integer(4);
  const auto flags = input.integer(1);
  out.type = flags & 63;
  const auto refHeader = input.integer(1);
  auto refCount = refHeader >> 5;
  if (refCount == 7) {
    // The high five count bits were already consumed.
    refCount = ((refHeader & 31) << 24) | input.integer(3);
    refCount &= 0x1fffffff;
    input.take((std::size_t(refCount) + 8) / 8);
  } else if (refCount > 4) {
    fail(ErrorCode::INVALID, "Invalid JBIG2 reference count");
  }
  if (refCount > budget.limits.maxObjects) {
    fail(ErrorCode::LIMIT, "JBIG2 reference limit exceeded");
  }
  budget.allocate(std::size_t(refCount) * sizeof(std::uint32_t));
  out.references.reserve(refCount);
  for (unsigned i = 0; i < refCount; ++i) {
    out.references.push_back(input.integer(out.number <= 256 ? 1 : out.number <= 65536 ? 2 : 4));
  }
  out.page = input.integer(flags & 64 ? 4 : 1);
  const auto length = input.integer(4);
  if (length == 0xffffffff) {
    fail(ErrorCode::UNSUPPORTED, "Unbounded JBIG2 segment length");
  }
  out.bytes = input.take(length);
  return out;
}

void segments(Input &input, Bitmap &image, bool globals, Budget &budget) {
  bool pageSeen{};
  while (!input.empty()) {
    const auto item = segment(input, budget);
    Input data(item.bytes);
    switch (item.type) {
    case 48: {
      if (globals || pageSeen) {
        fail(ErrorCode::INVALID, "Repeated JBIG2 page information");
      }
      pageSeen = true;
      const auto w = data.integer(4), h = data.integer(4);
      if (w != image.width || h != image.height) {
        fail(ErrorCode::INVALID, "JBIG2 image dimensions differ from PDF");
      }
      data.take(8);
      const auto flags = data.integer(1);
      data.take(2);
      if (flags & 4) {
        std::fill(image.pixels.begin(), image.pixels.end(), std::uint8_t{1});
      }
      break;
    }
    case 38:
    case 39: {
      if (globals || !pageSeen || !item.references.empty()) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 generic region references");
      }
      const auto w = data.integer(4), h = data.integer(4), x = data.integer(4), y = data.integer(4),
                 flags = data.integer(1);
      auto region = generic(data, w, h, budget);
      combine(image, region, x, y, flags & 7, budget);
      break;
    }
    case 49:
    case 50:
    case 51:
    case 52:
    case 62:
      break;
    default:
      fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 segment type");
    }
  }
  if (!globals && !pageSeen) {
    fail(ErrorCode::INVALID, "Missing JBIG2 page information");
  }
}
} // namespace jbig2

std::vector<std::uint8_t> decodeJbig2(std::span<const std::uint8_t> bytes, std::span<const std::uint8_t> globals,
                                      std::size_t width, std::size_t height, Budget &budget) {
  jbig2::Bitmap image(width, height, budget);
  jbig2::Input globalInput(globals), input(bytes);
  jbig2::segments(globalInput, image, true, budget);
  jbig2::segments(input, image, false, budget);
  for (std::size_t y = 0; y < height; ++y) {
    budget.charge(width);
    for (std::size_t x = 0; x < width; ++x) {
      auto &v = image.pixels[y * width + x];
      v = v ? 0 : 255;
    }
  }
  return std::move(image.pixels);
}
} // namespace reader_pdf::detail
