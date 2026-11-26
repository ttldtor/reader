// Copyright (c) 2026 ttldtor and Lev Matyushkin.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// JB2 algorithms adapted from djvu-jb2 0.46.0 (MIT), revision c8e86c93214f9f10093c2c696945cfef0c9e500d.

#include "jb2.hpp"
#include "zp.hpp"

#include <array>
#include <limits>
#include <utility>

namespace reader::djvu {
namespace {
constexpr std::int32_t MAX_NUMBER = 262142;
constexpr std::int32_t MIN_NUMBER = -262143;
constexpr std::size_t MAX_RECORDS = 65536;
constexpr std::size_t EOF_SLACK_BYTES = 16;

enum NumberContext : std::size_t {
  RECORD,
  IMAGE_SIZE,
  SYMBOL_WIDTH,
  SYMBOL_HEIGHT,
  INHERITED_SIZE,
  SYMBOL_INDEX,
  WIDTH_DIFFERENCE,
  HEIGHT_DIFFERENCE,
  ABSOLUTE_X,
  ABSOLUTE_Y,
  COMMENT_LENGTH,
  COMMENT_BYTE,
  LINE_X,
  LINE_Y,
  OFFSET_X,
  OFFSET_Y,
  NUMBER_CONTEXT_COUNT
};

struct NumberNode {
  std::uint8_t state{};
  std::size_t left{};
  std::size_t right{};
};

// Every number context has a separate root in one budgeted arena. No unaccounted map allocations.
class Numbers {
public:
  explicit Numbers(Context &context) : context_(context), nodes_(&context.memory) {
    reset();
  }

  void reset() {
    nodes_.clear();
    nodes_.resize(NUMBER_CONTEXT_COUNT + 1);

    for (std::size_t i = 0; i < roots_.size(); ++i) {
      roots_[i] = i + 1;
    }
  }

  std::int32_t decode(ZpDecoder &zp, NumberContext which, std::int32_t low, std::int32_t high) {
    if (low > high) {
      invalid("JB2 invalid number range");
    }

    const auto initialLow = low;
    const auto initialHigh = high;
    std::int64_t lo = low;
    std::int64_t hi = high;
    std::int64_t cutoff = 0;
    std::uint64_t range = std::numeric_limits<std::uint32_t>::max();
    unsigned phase = 1;
    bool negative = false;
    auto node = roots_[which];

    while (range != 1) {
      context_.step();

      const bool decision = lo >= cutoff || (hi >= cutoff && zp.decodeBit(nodes_[node].state));
      auto next = decision ? nodes_[node].right : nodes_[node].left;

      if (!next) {
        next = nodes_.size();
        nodes_.push_back({});

        if (decision) {
          nodes_[node].right = next;
        } else {
          nodes_[node].left = next;
        }
      }

      node = next;

      if (phase == 1) {
        negative = !decision;

        if (negative) {
          const auto saved = -lo - 1;

          lo = -hi - 1;
          hi = saved;
        }

        phase = 2;
        cutoff = 1;
      } else if (phase == 2) {
        if (decision) {
          cutoff = cutoff * 2 + 1;

          if (cutoff > (std::int64_t{1} << 32)) {
            invalid("JB2 number code exceeds range");
          }
        } else {
          phase = 3;
          range = static_cast<std::uint64_t>((cutoff + 1) / 2);
          cutoff = range == 1 ? 0 : cutoff - static_cast<std::int64_t>(range / 2);
        }
      } else {
        range /= 2;

        if (range != 1) {
          cutoff += decision ? static_cast<std::int64_t>(range / 2) : -static_cast<std::int64_t>(range / 2);
        } else if (!decision) {
          --cutoff;
        }
      }
    }

    const auto value = negative ? -cutoff - 1 : cutoff;

    if (value < initialLow || value > initialHigh) {
      invalid("JB2 number outside its declared range");
    }

    return static_cast<std::int32_t>(value);
  }

private:
  Context &context_;
  Vector<NumberNode> nodes_;
  std::array<std::size_t, NUMBER_CONTEXT_COUNT> roots_{};
};

std::size_t stride(std::int32_t width) {
  return (static_cast<std::size_t>(width) + 7) / 8;
}

std::uint32_t pixel(const Jb2Symbol &symbol, std::int64_t row, std::int64_t column) {
  if (row < 0 || column < 0 || row >= symbol.height || column >= symbol.width) {
    return 0;
  }

  const auto offset = static_cast<std::size_t>(row) * stride(symbol.width) + static_cast<std::size_t>(column) / 8;

  return (symbol.packedBitmap[offset] >> (7 - (static_cast<unsigned>(column) & 7))) & 1;
}

void setPixel(Jb2Symbol &symbol, std::int32_t row, std::int32_t column) {
  symbol.packedBitmap[static_cast<std::size_t>(row) * stride(symbol.width) + static_cast<std::size_t>(column) / 8] |=
    static_cast<std::uint8_t>(0x80u >> (static_cast<unsigned>(column) & 7));
}

Jb2Symbol makeSymbol(std::int32_t width, std::int32_t height, Context &context) {
  if (width < 0 || height < 0 || width > MAX_NUMBER * 2 || height > MAX_NUMBER * 2) {
    invalid("JB2 invalid symbol dimensions");
  }

  if (width && height) {
    context.checkPixels(static_cast<std::size_t>(width), static_cast<std::size_t>(height));
  }

  Jb2Symbol result(&context.memory);

  result.width = width;
  result.height = height;
  result.packedBitmap.resize(stride(width) * static_cast<std::size_t>(height));

  return result;
}

Jb2Symbol cloneSymbol(const Jb2Symbol &source, Context &context) {
  context.step(source.packedBitmap.size());

  auto result = makeSymbol(source.width, source.height, context);

  result.packedBitmap = source.packedBitmap;

  return result;
}

Jb2Symbol cropSymbol(Jb2Symbol symbol, Context &context) {
  if (!symbol.width || !symbol.height) {
    return makeSymbol(0, 0, context);
  }

  std::int32_t minRow = symbol.height;
  std::int32_t minCol = symbol.width;
  std::int32_t maxRow = -1;
  std::int32_t maxCol = -1;

  for (std::int32_t row = 0; row < symbol.height; ++row) {
    context.step(static_cast<std::size_t>(symbol.width) + 1);

    for (std::int32_t col = 0; col < symbol.width; ++col) {
      if (pixel(symbol, row, col)) {
        minRow = std::min(minRow, row);
        minCol = std::min(minCol, col);
        maxRow = std::max(maxRow, row);
        maxCol = std::max(maxCol, col);
      }
    }
  }

  if (maxRow < 0) {
    return makeSymbol(0, 0, context);
  }

  if (minRow == 0 && minCol == 0 && maxRow + 1 == symbol.height && maxCol + 1 == symbol.width) {
    return symbol;
  }

  auto cropped = makeSymbol(maxCol - minCol + 1, maxRow - minRow + 1, context);

  for (std::int32_t row = 0; row < cropped.height; ++row) {
    context.step(static_cast<std::size_t>(cropped.width) + 1);

    for (std::int32_t col = 0; col < cropped.width; ++col) {
      if (pixel(symbol, row + minRow, col + minCol)) {
        setPixel(cropped, row, col);
      }
    }
  }

  return cropped;
}

struct Layout {
  std::int64_t firstLeft = -1;
  std::int64_t firstBottom{};
  std::int64_t lastRight{};
  std::array<std::int64_t, 3> baseline{};
  std::size_t baselineIndex{};

  std::int64_t median() const {
    const auto [a, b, c] = baseline;

    return std::max(std::min(a, b), std::min(std::max(a, b), c));
  }
};

class Decoder {
public:
  Decoder(Bytes input, const Jb2Dictionary *shared, Context &context, bool dictionary)
      : context_(context), zp_(input, context), numbers_(context), local_(&context.memory), shared_(shared),
        dictionary_(dictionary) {
    auto record = number(RECORD, 0, 11);

    if (record == 9) {
      inheritedCount_ = static_cast<std::size_t>(number(INHERITED_SIZE, 0, MAX_NUMBER));
      record = number(RECORD, 0, 11);
    }

    if (record != 0) {
      invalid("JB2 stream does not start with start-of-image");
    }

    width_ = number(IMAGE_SIZE, 0, MAX_NUMBER);
    height_ = number(IMAGE_SIZE, 0, MAX_NUMBER);
    std::uint8_t flag = 0;

    if (zp_.decodeBit(flag)) {
      invalid("JB2 reserved header flag is set");
    }

    if (inheritedCount_ && (!shared_ || inheritedCount_ > shared_->symbols.size())) {
      invalid("JB2 required shared dictionary is missing or too small");
    }

    if (!dictionary_) {
      context_.checkPixels(static_cast<std::size_t>(width_), static_cast<std::size_t>(height_));
    }

    layout_.firstBottom = static_cast<std::int64_t>(height_) - 1;
  }

  Jb2Image image(bool indexed) {
    Jb2Image result(&context_.memory);

    result.width = static_cast<std::uint32_t>(width_);
    result.height = static_cast<std::uint32_t>(height_);
    result.packedBitmap.resize(stride(width_) * static_cast<std::size_t>(height_));

    if (indexed) {
      result.blitIndex.resize(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_), -1);
    }

    records(&result);

    return result;
  }

  Jb2Dictionary dictionary() {
    records(nullptr);

    Jb2Dictionary result(&context_.memory);

    result.symbols.reserve(inheritedCount_ + local_.size());

    for (std::size_t i = 0; i < inheritedCount_; ++i) {
      result.symbols.push_back(cloneSymbol(shared_->symbols[i], context_));
    }

    for (auto &symbol : local_) {
      result.symbols.push_back(std::move(symbol));
    }

    return result;
  }

private:
  std::int32_t number(NumberContext which, std::int32_t low, std::int32_t high) {
    if (zp_.syntheticBytes() > EOF_SLACK_BYTES) {
      invalid("JB2 stream is truncated");
    }

    return numbers_.decode(zp_, which, low, high);
  }

  std::size_t dictionarySize() const {
    return inheritedCount_ + local_.size();
  }

  const Jb2Symbol &symbolAt(std::size_t index) const {
    if (index >= dictionarySize()) {
      invalid("JB2 symbol index exceeds dictionary");
    }

    return index < inheritedCount_ ? shared_->symbols[index] : local_[index - inheritedCount_];
  }

  std::size_t reference() {
    if (!dictionarySize()) {
      invalid("JB2 reference to an empty dictionary");
    }

    return static_cast<std::size_t>(number(SYMBOL_INDEX, 0, static_cast<std::int32_t>(dictionarySize() - 1)));
  }

  Jb2Symbol direct() {
    const auto width = number(SYMBOL_WIDTH, 0, MAX_NUMBER);
    const auto height = number(SYMBOL_HEIGHT, 0, MAX_NUMBER);
    auto symbol = makeSymbol(width, height, context_);

    if (!width || !height) {
      return symbol;
    }

    // Decode top to bottom. Context bits are 3 pixels from row +2, 5 from row +1, and 2 from this row.
    for (std::int32_t row = height; row-- > 0;) {
      context_.step(static_cast<std::size_t>(width) + 1);

      for (std::int32_t col = 0; col < width; ++col) {
        const auto context = (pixel(symbol, row + 2, col - 1) << 9) | (pixel(symbol, row + 2, col) << 8) |
                             (pixel(symbol, row + 2, col + 1) << 7) | (pixel(symbol, row + 1, col - 2) << 6) |
                             (pixel(symbol, row + 1, col - 1) << 5) | (pixel(symbol, row + 1, col) << 4) |
                             (pixel(symbol, row + 1, col + 1) << 3) | (pixel(symbol, row + 1, col + 2) << 2) |
                             (pixel(symbol, row, col - 2) << 1) | pixel(symbol, row, col - 1);

        if (zp_.decodeBit(directContexts_[context])) {
          setPixel(symbol, row, col);
        }
      }

      checkEnd();
    }

    return symbol;
  }

  Jb2Symbol refinement() {
    const auto index = reference();
    const auto &matched = symbolAt(index);
    const auto width = matched.width + number(WIDTH_DIFFERENCE, MIN_NUMBER, MAX_NUMBER);
    const auto height = matched.height + number(HEIGHT_DIFFERENCE, MIN_NUMBER, MAX_NUMBER);
    auto child = makeSymbol(width, height, context_);

    if (!width || !height) {
      return child;
    }

    // Floor the half difference exactly as the bottom-up bitmap convention requires.
    const auto rowShift = (matched.height ? (matched.height - 1) / 2 : -1) - (height - 1) / 2;
    const auto colShift = (matched.width ? (matched.width - 1) / 2 : -1) - (width - 1) / 2;

    for (std::int32_t row = height; row-- > 0;) {
      context_.step(static_cast<std::size_t>(width) * 4 + 1);

      for (std::int32_t col = 0; col < width; ++col) {
        const auto mr = row + rowShift;
        const auto mc = col + colShift;
        const auto context = (pixel(child, row + 1, col - 1) << 10) | (pixel(child, row + 1, col) << 9) |
                             (pixel(child, row + 1, col + 1) << 8) | (pixel(child, row, col - 1) << 7) |
                             (pixel(matched, mr + 1, mc) << 6) | (pixel(matched, mr, mc - 1) << 5) |
                             (pixel(matched, mr, mc) << 4) | (pixel(matched, mr, mc + 1) << 3) |
                             (pixel(matched, mr - 1, mc - 1) << 2) | (pixel(matched, mr - 1, mc) << 1) |
                             pixel(matched, mr - 1, mc + 1);

        if (zp_.decodeBit(refinementContexts_[context])) {
          setPixel(child, row, col);
        }
      }

      checkEnd();
    }

    return child;
  }

  std::pair<std::int64_t, std::int64_t> coordinates(const Jb2Symbol &symbol) {
    std::int64_t x;
    std::int64_t y;

    if (zp_.decodeBit(offsetType_)) {
      const auto dx = number(LINE_X, MIN_NUMBER, MAX_NUMBER);
      const auto dy = number(LINE_Y, MIN_NUMBER, MAX_NUMBER);

      x = layout_.firstLeft + dx;
      y = layout_.firstBottom + dy - symbol.height + 1;
      layout_.firstLeft = x;
      layout_.firstBottom = y;
      layout_.baseline.fill(y);
    } else {
      const auto dx = number(OFFSET_X, MIN_NUMBER, MAX_NUMBER);
      const auto dy = number(OFFSET_Y, MIN_NUMBER, MAX_NUMBER);

      x = layout_.lastRight + dx;
      y = layout_.median() + dy;
    }

    layout_.baseline[layout_.baselineIndex] = y;
    layout_.baselineIndex = (layout_.baselineIndex + 1) % layout_.baseline.size();
    layout_.lastRight = x + symbol.width - 1;

    return {x, y};
  }

  void blit(Jb2Image &page, const Jb2Symbol &symbol, std::int64_t x, std::int64_t y) {
    context_.step(static_cast<std::size_t>(symbol.width) * static_cast<std::size_t>(symbol.height));

    if (!symbol.width || !symbol.height) {
      ++page.blitCount;

      return;
    }

    const auto firstRow = std::max<std::int64_t>(0, -y);
    const auto lastRow = std::min<std::int64_t>(symbol.height, static_cast<std::int64_t>(height_) - y);
    const auto firstCol = std::max<std::int64_t>(0, -x);
    const auto lastCol = std::min<std::int64_t>(symbol.width, static_cast<std::int64_t>(width_) - x);

    for (auto row = firstRow; row < lastRow; ++row) {
      context_.step();

      for (auto col = firstCol; col < lastCol; ++col) {
        if (!pixel(symbol, row, col)) {
          continue;
        }

        const auto topRow = static_cast<std::size_t>(height_ - 1 - (y + row));
        const auto column = static_cast<std::size_t>(x + col);

        page.packedBitmap[topRow * stride(width_) + column / 8] |= static_cast<std::uint8_t>(0x80u >> (column & 7));

        if (!page.blitIndex.empty()) {
          page.blitIndex[topRow * static_cast<std::size_t>(width_) + column] =
            static_cast<std::int32_t>(page.blitCount);
        }
      }
    }

    ++page.blitCount;
  }

  void checkEnd() const {
    if (zp_.syntheticBytes() > EOF_SLACK_BYTES) {
      invalid("JB2 stream is truncated");
    }
  }

  void records(Jb2Image *page) {
    for (std::size_t count = 0; count < MAX_RECORDS; ++count) {
      context_.step();
      checkEnd();

      const auto record = number(RECORD, 0, 11);

      if (record == 11) {
        checkEnd();

        return;
      }

      if (record == 9) {
        // After start-of-image this record resets numerical coding contexts only.
        numbers_.reset();

        continue;
      }

      if (record == 10) {
        const auto length = number(COMMENT_LENGTH, 0, MAX_NUMBER);

        for (std::int32_t i = 0; i < length; ++i) {
          number(COMMENT_BYTE, 0, 255);
        }

        continue;
      }

      if (dictionary_ && record != 2 && record != 5) {
        invalid("JB2 page record in dictionary stream");
      }

      if (record == 7) {
        const auto &symbol = symbolAt(reference());
        const auto [x, y] = coordinates(symbol);

        blit(*page, symbol, x, y);

        continue;
      }

      if (record < 1 || record > 8) {
        invalid("JB2 unexpected record type");
      }

      auto symbol = record >= 4 && record <= 6 ? refinement() : direct();
      const bool addToDictionary = record == 1 || record == 2 || record == 4 || record == 5;
      const bool draw = record != 2 && record != 5;

      if (draw) {
        if (record == 8) {
          const auto left = number(ABSOLUTE_X, 1, width_);
          const auto top = number(ABSOLUTE_Y, 1, height_);

          blit(*page, symbol, left - 1, top - symbol.height);
        } else {
          const auto [x, y] = coordinates(symbol);

          blit(*page, symbol, x, y);
        }
      }

      if (addToDictionary) {
        if (dictionarySize() >= MAX_RECORDS + MAX_NUMBER) {
          invalid("JB2 dictionary has too many symbols");
        }

        local_.push_back(cropSymbol(std::move(symbol), context_));
      }
    }

    invalid("JB2 record limit exceeded");
  }

  Context &context_;
  ZpDecoder zp_;
  Numbers numbers_;
  Vector<Jb2Symbol> local_;
  const Jb2Dictionary *shared_;
  std::size_t inheritedCount_{};
  bool dictionary_;
  std::int32_t width_{};
  std::int32_t height_{};
  Layout layout_;
  std::uint8_t offsetType_{};
  std::array<std::uint8_t, 1024> directContexts_{};
  std::array<std::uint8_t, 2048> refinementContexts_{};
};
} // namespace

Jb2Dictionary decodeJb2Dictionary(Bytes input, const Jb2Dictionary *inherited, Context &context) {
  context.step();

  return Decoder(input, inherited, context, true).dictionary();
}

Jb2Image decodeJb2(Bytes input, const Jb2Dictionary *shared, Context &context, bool indexed) {
  context.step();

  return Decoder(input, shared, context, false).image(indexed);
}
} // namespace reader::djvu
