// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/document.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace reader::formats {
/** A single monotonically consumed limit in bytes or work units.
 * A failed charge leaves the balance unchanged. Share by reference across passes.
 */
class ParseBudget {
public:
  ParseBudget(std::size_t maximum, std::string_view message) : maximum_(maximum), message_(message) {
  }

  ParseBudget(const ParseBudget &) = delete;
  ParseBudget &operator=(const ParseBudget &) = delete;

  [[nodiscard]] std::size_t remaining() const noexcept {
    return maximum_ - used_;
  }

  [[nodiscard]] std::size_t used() const noexcept {
    return used_;
  }

  void charge(std::size_t count = 1) {
    if (count > remaining()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, message_);
    }

    used_ += count;
  }

  void chargeProduct(std::size_t count, std::size_t unitSize) {
    if (unitSize != 0 && count > remaining() / unitSize) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, message_);
    }

    used_ += count * unitSize;
  }

private:
  std::size_t maximum_;
  std::size_t used_{};
  std::string message_;
};

/** The returned view borrows the input. Check file offsets before narrowing to size_t. */
inline std::span<const std::uint8_t> checkedSlice(std::span<const std::uint8_t> input, std::uint64_t offset,
                                                  std::uint64_t length, std::string_view message) {
  if (offset > input.size() || length > input.size() - offset) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string(message));
  }

  return input.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
}
} // namespace reader::formats
