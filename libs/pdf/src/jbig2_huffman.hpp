// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "jbig2_tables.hpp"

namespace reader_pdf::detail::jbig2 {
class Bits {
  std::span<const std::uint8_t> bytes_;
  Budget &budget_;
  std::size_t position_{};

public:
  Bits(std::span<const std::uint8_t> bytes, Budget &budget) : bytes_(bytes), budget_(budget) {
  }

  void charge(std::size_t count) {
    budget_.charge(count);
  }

  std::uint32_t read(unsigned count) {
    budget_.charge(count);
    if (count > 32 || count > bytes_.size() * 8 - position_) {
      fail(ErrorCode::INVALID, "Truncated JBIG2 Huffman data");
    }
    std::uint32_t result{};
    while (count--) {
      result = (result << 1) | ((bytes_[position_ / 8] >> (7 - position_ % 8)) & 1);
      ++position_;
    }
    return result;
  }

  void align() {
    position_ = (position_ + 7) / 8 * 8;
  }

  std::span<const std::uint8_t> take(std::size_t count) {
    align();
    if (count > bytes_.size() - position_ / 8) {
      fail(ErrorCode::INVALID, "Truncated JBIG2 bitmap data");
    }
    auto result = bytes_.subspan(position_ / 8, count);
    position_ += count * 8;
    return result;
  }
};

class Huffman {
  std::vector<HuffmanRow> rows_;

public:
  Huffman() = default;

  Huffman(std::span<const HuffmanRow> rows, Budget &budget) {
    budget.charge(rows.size() * 33);
    budget.allocate(rows.size() * sizeof(HuffmanRow));
    rows_.assign(rows.begin(), rows.end());
    std::array<unsigned, 33> counts{};
    for (const auto &row : rows_) {
      if (row.length > 32 || row.extra > 32) {
        fail(ErrorCode::INVALID, "Invalid JBIG2 Huffman length");
      }
      ++counts[row.length];
    }
    std::uint64_t code{};
    for (unsigned length = 1; length <= 32; ++length) {
      code = (code + (length > 1 ? counts[length - 1] : 0)) * 2;
      if (code + counts[length] > (std::uint64_t{1} << length)) {
        fail(ErrorCode::INVALID, "Oversubscribed JBIG2 Huffman table");
      }
      for (auto &row : rows_) {
        if (row.length == length)
          row.code = static_cast<std::uint32_t>(code++);
      }
      code -= counts[length];
    }
    std::erase_if(rows_, [](const auto &row) {
      return row.length == 0;
    });
    std::sort(rows_.begin(), rows_.end(), [&](const auto &a, const auto &b) {
      budget.charge();
      return std::pair{a.length, a.code} < std::pair{b.length, b.code};
    });
  }

  Huffman copy(Budget &budget) const {
    return Huffman(rows_, budget);
  }

  std::optional<std::int64_t> decode(Bits &bits) const {
    std::uint32_t code{};
    for (unsigned length = 1; length <= 32; ++length) {
      code = (code << 1) | bits.read(1);
      const auto target = std::pair{length, code};
      const auto found = std::lower_bound(rows_.begin(), rows_.end(), target, [&](const auto &row, const auto key) {
        bits.charge(1);
        return std::pair{row.length, row.code} < key;
      });
      if (found != rows_.end() && found->length == length && found->code == code) {
        if (found->kind == 2)
          return {};
        const auto delta = bits.read(found->extra);
        return found->kind == 1 ? found->first - delta : found->first + delta;
      }
    }
    fail(ErrorCode::INVALID, "Unknown JBIG2 Huffman code");
  }

  std::int64_t value(Bits &bits) const {
    const auto result = decode(bits);
    if (!result)
      fail(ErrorCode::INVALID, "Unexpected JBIG2 out-of-band value");
    return *result;
  }
};

inline Huffman standard(unsigned number, Budget &budget) {
#define JBIG2_TABLE(n)                                                                                                 \
  case n:                                                                                                              \
    return Huffman(TABLE_##n, budget)
  switch (number) {
    JBIG2_TABLE(1);
    JBIG2_TABLE(2);
    JBIG2_TABLE(3);
    JBIG2_TABLE(4);
    JBIG2_TABLE(5);
    JBIG2_TABLE(6);
    JBIG2_TABLE(7);
    JBIG2_TABLE(8);
    JBIG2_TABLE(9);
    JBIG2_TABLE(10);
    JBIG2_TABLE(11);
    JBIG2_TABLE(12);
    JBIG2_TABLE(13);
    JBIG2_TABLE(14);
    JBIG2_TABLE(15);
  default:
    fail(ErrorCode::INVALID, "Unknown JBIG2 standard table");
  }
#undef JBIG2_TABLE
}
} // namespace reader_pdf::detail::jbig2
