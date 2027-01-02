// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "syntax.hpp"

namespace reader_pdf::detail::jbig2 {
// ITU-T T.88 Annex E. Context bytes encode the probability state and MPS.
class Arithmetic {
  struct State {
    std::uint16_t qe;
    std::uint8_t nextMps, nextLps;
    bool flip;
  };

  static constexpr State STATES[] = {
    {0x5601, 1, 1, true},    {0x3401, 2, 6, false},   {0x1801, 3, 9, false},   {0x0ac1, 4, 12, false},
    {0x0521, 5, 29, false},  {0x0221, 38, 33, false}, {0x5601, 7, 6, true},    {0x5401, 8, 14, false},
    {0x4801, 9, 14, false},  {0x3801, 10, 14, false}, {0x3001, 11, 17, false}, {0x2401, 12, 18, false},
    {0x1c01, 13, 20, false}, {0x1601, 29, 21, false}, {0x5601, 15, 14, true},  {0x5401, 16, 14, false},
    {0x5101, 17, 15, false}, {0x4801, 18, 16, false}, {0x3801, 19, 17, false}, {0x3401, 20, 18, false},
    {0x3001, 21, 19, false}, {0x2801, 22, 19, false}, {0x2401, 23, 20, false}, {0x2201, 24, 21, false},
    {0x1c01, 25, 22, false}, {0x1801, 26, 23, false}, {0x1601, 27, 24, false}, {0x1401, 28, 25, false},
    {0x1201, 29, 26, false}, {0x1101, 30, 27, false}, {0x0ac1, 31, 28, false}, {0x09c1, 32, 29, false},
    {0x08a1, 33, 30, false}, {0x0521, 34, 31, false}, {0x0441, 35, 32, false}, {0x02a1, 36, 33, false},
    {0x0221, 37, 34, false}, {0x0141, 38, 35, false}, {0x0111, 39, 36, false}, {0x0085, 40, 37, false},
    {0x0049, 41, 38, false}, {0x0025, 42, 39, false}, {0x0015, 43, 40, false}, {0x0009, 44, 41, false},
    {0x0005, 45, 42, false}, {0x0001, 45, 43, false}, {0x5601, 46, 46, false}};

  std::span<const std::uint8_t> bytes_;
  Budget &budget_;
  std::size_t position_{};
  std::uint32_t interval_{0x8000}, code_{};
  unsigned bits_{};

  void byteIn() {
    const auto current = bytes_[position_];
    const auto next = position_ + 1 < bytes_.size() ? bytes_[position_ + 1] : 255;
    if (current == 255) {
      if (next > 143) {
        code_ += 0xff00;
        bits_ = 8;
      } else {
        ++position_;
        code_ += std::uint32_t(next) << 9;
        bits_ = 7;
      }
    } else {
      if (position_ + 1 == bytes_.size()) {
        fail(ErrorCode::INVALID, "Truncated JBIG2 arithmetic data");
      }
      ++position_;
      code_ += std::uint32_t(next) << 8;
      bits_ = 8;
    }
  }

public:
  Arithmetic(std::span<const std::uint8_t> bytes, Budget &budget) : bytes_(bytes), budget_(budget) {
    if (bytes.size() < 2) {
      fail(ErrorCode::INVALID, "Missing JBIG2 arithmetic data");
    }
    code_ = std::uint32_t(bytes[0]) << 16;
    byteIn();
    code_ <<= 7;
    bits_ -= 7;
  }

  bool bit(std::uint8_t &context) {
    budget_.charge();
    const auto &state = STATES[context >> 1];
    const bool mps = (context & 1) != 0;
    bool result = mps;
    interval_ -= state.qe;
    if ((code_ >> 16) < state.qe) {
      if (interval_ < state.qe) {
        context = static_cast<std::uint8_t>((state.nextMps << 1) | unsigned(mps));
      } else {
        result = !mps;
        context = static_cast<std::uint8_t>((state.nextLps << 1) | unsigned(mps != state.flip));
      }
      interval_ = state.qe;
    } else {
      code_ -= std::uint32_t(state.qe) << 16;
      if (interval_ >= 0x8000) {
        return result;
      }
      if (interval_ < state.qe) {
        result = !mps;
        context = static_cast<std::uint8_t>((state.nextLps << 1) | unsigned(mps != state.flip));
      } else {
        context = static_cast<std::uint8_t>((state.nextMps << 1) | unsigned(mps));
      }
    }
    do {
      if (!bits_) {
        byteIn();
      }
      interval_ <<= 1;
      code_ <<= 1;
      --bits_;
    } while (interval_ < 0x8000);
    return result;
  }
};
} // namespace reader_pdf::detail::jbig2
