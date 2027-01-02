// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "syntax.hpp"

namespace reader_pdf::detail {
namespace fax {
struct Code {
  unsigned run{};
  unsigned bits{};
};

// ITU-T T.4 tables 2, 3a and 3b. Entries are indexed by run length.
// https://www.itu.int/rec/T-REC-T.4-199904-S/en
constexpr std::string_view WHITE_TERMINATING[] = {
  "00110101", "000111",   "0111",     "1000",     "1011",     "1100",     "1110",     "1111",
  "10011",    "10100",    "00111",    "01000",    "001000",   "000011",   "110100",   "110101",
  "101010",   "101011",   "0100111",  "0001100",  "0001000",  "0010111",  "0000011",  "0000100",
  "0101000",  "0101011",  "0010011",  "0100100",  "0011000",  "00000010", "00000011", "00011010",
  "00011011", "00010010", "00010011", "00010100", "00010101", "00010110", "00010111", "00101000",
  "00101001", "00101010", "00101011", "00101100", "00101101", "00000100", "00000101", "00001010",
  "00001011", "01010010", "01010011", "01010100", "01010101", "00100100", "00100101", "01011000",
  "01011001", "01011010", "01011011", "01001010", "01001011", "00110010", "00110011", "00110100"};
constexpr std::string_view BLACK_TERMINATING[] = {
  "0000110111",   "010",          "11",           "10",           "011",          "0011",         "0010",
  "00011",        "000101",       "000100",       "0000100",      "0000101",      "0000111",      "00000100",
  "00000111",     "000011000",    "0000010111",   "0000011000",   "0000001000",   "00001100111",  "00001101000",
  "00001101100",  "00000110111",  "00000101000",  "00000010111",  "00000011000",  "000011001010", "000011001011",
  "000011001100", "000011001101", "000001101000", "000001101001", "000001101010", "000001101011", "000011010010",
  "000011010011", "000011010100", "000011010101", "000011010110", "000011010111", "000001101100", "000001101101",
  "000011011010", "000011011011", "000001010100", "000001010101", "000001010110", "000001010111", "000001100100",
  "000001100101", "000001010010", "000001010011", "000000100100", "000000110111", "000000111000", "000000100111",
  "000000101000", "000001011000", "000001011001", "000000101011", "000000101100", "000001011010", "000001100110",
  "000001100111"};
constexpr std::string_view WHITE_MAKEUP[] = {
  "11011",     "10010",     "010111",    "0110111",   "00110110",  "00110111",  "01100100",  "01100101",  "01101000",
  "01100111",  "011001100", "011001101", "011010010", "011010011", "011010100", "011010101", "011010110", "011010111",
  "011011000", "011011001", "011011010", "011011011", "010011000", "010011001", "010011010", "011000",    "010011011"};
constexpr std::string_view BLACK_MAKEUP[] = {
  "0000001111",    "000011001000",  "000011001001",  "000001011011",  "000000110011",  "000000110100",  "000000110101",
  "0000001101100", "0000001101101", "0000001001010", "0000001001011", "0000001001100", "0000001001101", "0000001110010",
  "0000001110011", "0000001110100", "0000001110101", "0000001110110", "0000001110111", "0000001010010", "0000001010011",
  "0000001010100", "0000001010101", "0000001011010", "0000001011011", "0000001100100", "0000001100101"};
constexpr std::string_view COMMON_MAKEUP[] = {
  "00000001000",  "00000001100",  "00000001101",  "000000010010", "000000010011", "000000010100", "000000010101",
  "000000010110", "000000010111", "000000011100", "000000011101", "000000011110", "000000011111"};

consteval auto table(bool black) {
  std::array<Code, 8192> result{};
  const auto insert = [&](std::string_view bits, unsigned run) {
    unsigned code{};
    for (const auto bit : bits) {
      code = 2 * code + unsigned(bit == '1');
    }
    const auto suffix = 13 - static_cast<unsigned>(bits.size());
    for (unsigned n = 0; n < (1u << suffix); ++n) {
      result[(code << suffix) | n] = {run, static_cast<unsigned>(bits.size())};
    }
  };
  for (unsigned i = 0; i < 64; ++i) {
    insert(black ? BLACK_TERMINATING[i] : WHITE_TERMINATING[i], i);
  }
  for (unsigned i = 0; i < 27; ++i) {
    insert(black ? BLACK_MAKEUP[i] : WHITE_MAKEUP[i], 64 * (i + 1));
  }
  for (unsigned i = 0; i < 13; ++i) {
    insert(COMMON_MAKEUP[i], 1792 + 64 * i);
  }
  return result;
}

inline constexpr auto WHITE = table(false);
inline constexpr auto BLACK = table(true);

class Bits {
  std::span<const std::uint8_t> bytes_;
  Budget &budget_;
  std::size_t position_{};

public:
  Bits(std::span<const std::uint8_t> bytes, Budget &budget) : bytes_(bytes), budget_(budget) {
  }

  unsigned peek(unsigned count) const {
    unsigned result{};
    const auto first = position_ / 8;
    for (std::size_t i = 0; i < 3; ++i) {
      result = (result << 8) | (first + i < bytes_.size() ? bytes_[first + i] : 0);
    }
    return (result >> (24 - count - position_ % 8)) & ((1u << count) - 1);
  }

  void skip(unsigned count) {
    if (count > bytes_.size() * 8 - position_) {
      fail(ErrorCode::INVALID, "Truncated CCITT Fax image");
    }
    budget_.charge(count);
    position_ += count;
  }

  unsigned bit() {
    const auto result = peek(1);
    skip(1);
    return result;
  }

  void align() {
    skip(static_cast<unsigned>((8 - position_ % 8) % 8));
  }

  void eol() {
    std::size_t zeros{};
    while (!bit()) {
      ++zeros;
    }
    if (zeros < 11) {
      fail(ErrorCode::INVALID, "Missing CCITT Fax line marker");
    }
  }

  bool atEol() const {
    return bytes_.size() * 8 - position_ >= 12 && peek(12) == 1;
  }
};

inline std::size_t run(Bits &bits, bool black, std::size_t remaining) {
  std::size_t length{};
  for (;;) {
    const auto code = (black ? BLACK : WHITE)[bits.peek(13)];
    if (!code.bits || code.run > remaining - length) {
      fail(ErrorCode::INVALID, "Invalid CCITT Fax run length");
    }
    bits.skip(code.bits);
    length += code.run;
    if (code.run < 64) {
      return length;
    }
  }
}

struct Mode {
  enum class Kind {
    VERTICAL,
    HORIZONTAL,
    PASS
  };
  Kind kind{};
  int delta{};
};

inline Mode mode(Bits &bits) {
  if (bits.bit()) {
    return {Mode::Kind::VERTICAL, 0};
  }
  if (bits.bit()) {
    return {Mode::Kind::VERTICAL, bits.bit() ? 1 : -1};
  }
  if (bits.bit()) {
    return {Mode::Kind::HORIZONTAL};
  }
  if (bits.bit()) {
    return {Mode::Kind::PASS};
  }
  if (bits.bit()) {
    return {Mode::Kind::VERTICAL, bits.bit() ? 2 : -2};
  }
  if (bits.bit()) {
    return {Mode::Kind::VERTICAL, bits.bit() ? 3 : -3};
  }
  if (bits.bit()) {
    fail(ErrorCode::UNSUPPORTED, "CCITT Fax extension mode is unsupported");
  }
  fail(ErrorCode::INVALID, "Invalid CCITT Fax coding mode");
}
} // namespace fax

// Synchronous source borrowing. The returned samples own one byte per pixel.
// With blackIs1 the samples are 255 for black, otherwise 255 for white.
// T.6 can be used by a JBIG2 generic region with endOfBlock=false.
inline std::vector<std::uint8_t> decodeFax(std::span<const std::uint8_t> bytes, std::size_t width, std::size_t height,
                                           const FaxOptions &options, Budget &budget) {
  const auto count = byteCount(width, height, 1, budget.limits.maxDecodedBytes);
  if (budget.limits.maxSyntaxBytes / sizeof(std::size_t) < 4 ||
      width > budget.limits.maxSyntaxBytes / sizeof(std::size_t) / 2 - 2) {
    fail(ErrorCode::LIMIT, "CCITT Fax reference row exceeds the syntax limit");
  }

  budget.allocate(2 * (width + 2) * sizeof(std::size_t));
  budget.charge(count);
  const auto white = std::uint8_t(options.blackIs1 ? 0 : 255);
  std::vector<std::uint8_t> output(count, white);
  std::vector<std::size_t> reference, current;
  reference.reserve(width + 2);
  current.reserve(width + 2);
  reference.push_back(width);
  reference.push_back(width);
  fax::Bits bits(bytes, budget);
  std::size_t consecutive2d{};

  for (std::size_t y = 0; y < height; ++y) {
    budget.charge();
    if (options.byteAlign && y) {
      bits.align();
    }
    if (options.endOfLine || options.k > 0) {
      bits.eol();
    } else if (options.k == 0 && bits.atEol()) {
      bits.eol();
    }
    const bool oneDimensional = options.k == 0 || (options.k > 0 && bits.bit());
    if (options.k > 0) {
      if (oneDimensional) {
        consecutive2d = 0;
      } else if (y == 0 || ++consecutive2d >= static_cast<unsigned>(options.k)) {
        fail(ErrorCode::INVALID, "CCITT Fax mixed line cadence is inconsistent");
      }
    }

    current.clear();
    std::size_t position{};
    bool black{};
    bool initial = true;
    const auto paint = [&](std::size_t end) {
      if (end < position || end > width) {
        fail(ErrorCode::INVALID, "CCITT Fax transition exceeds its row");
      }
      budget.charge(end - position);
      if (black) {
        std::fill(output.begin() + y * width + position, output.begin() + y * width + end, std::uint8_t(255 - white));
      }
      position = end;
    };
    const auto transition = [&](std::size_t end) {
      paint(end);
      if (current.size() >= width + 1) {
        fail(ErrorCode::INVALID, "CCITT Fax row has too many transitions");
      }
      current.push_back(end);
      black = !black;
    };

    while (position < width) {
      budget.charge();
      if (oneDimensional) {
        transition(position + fax::run(bits, black, width - position));
      } else {
        const auto m = fax::mode(bits);
        if (m.kind == fax::Mode::Kind::HORIZONTAL) {
          transition(position + fax::run(bits, black, width - position));
          transition(position + fax::run(bits, black, width - position));
        } else {
          auto next = std::lower_bound(reference.begin(), reference.end(), position + (initial ? 0 : 1));
          auto index = static_cast<std::size_t>(next - reference.begin());
          if (index % 2 != static_cast<unsigned>(black)) {
            ++index;
          }
          const auto b1 = index < reference.size() ? reference[index] : width;
          const auto b2 = index + 1 < reference.size() ? reference[index + 1] : width;
          if (m.kind == fax::Mode::Kind::PASS) {
            if (b2 <= position) {
              fail(ErrorCode::INVALID, "CCITT Fax pass does not advance");
            }
            paint(b2);
          } else {
            const auto nextPosition = static_cast<std::int64_t>(b1) + m.delta;
            if (nextPosition < 0) {
              fail(ErrorCode::INVALID, "CCITT Fax transition precedes its row");
            }
            transition(static_cast<std::size_t>(nextPosition));
          }
        }
      }
      initial = false;
    }

    // An imaginary transition beyond the last element completes the reference.
    current.push_back(width);
    reference.swap(current);
  }

  if (options.endOfBlock) {
    if (options.byteAlign) {
      bits.align();
    }
    const auto markers = options.k < 0 ? 2 : 6;
    for (int i = 0; i < markers; ++i) {
      bits.eol();
      if (options.k > 0) {
        if (!bits.bit()) {
          fail(ErrorCode::INVALID, "Invalid CCITT Fax end-of-block tag");
        }
      }
    }
  }
  return output;
}
} // namespace reader_pdf::detail
