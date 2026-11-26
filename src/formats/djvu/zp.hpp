// Copyright (c) 2026 ttldtor.
// Copyright (c) 2026 Lev Matyushkin.
// SPDX-License-Identifier: BSL-1.0 AND MIT

#pragma once

#include "codec.hpp"

namespace reader::djvu {
// ZP arithmetic decoding is allocation-free. Input and Context outlive this object.
class ZpDecoder {
public:
  explicit ZpDecoder(Bytes input, Context &context);

  bool decodeBit(std::uint8_t &state);
  bool decodePassthrough();
  bool decodePassthroughIw44();
  std::size_t syntheticBytes() const noexcept;
  bool isExhausted() const noexcept;

private:
  std::uint8_t readByte();
  void refill();
  void renormalize();
  bool decodeThreshold(std::uint32_t threshold);

  Bytes input_;
  Context &context_;
  std::size_t position_{};
  std::uint32_t interval_{};
  std::uint32_t code_{};
  std::uint32_t fence_{};
  std::uint32_t buffer_{};
  int bufferedBits_{};
};
} // namespace reader::djvu
