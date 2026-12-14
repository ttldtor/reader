// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>

namespace reader {
/** @brief Bounded, owning input values awaiting accepted fixed-page geometry. */
struct FixedPageScrollIntent {
  std::int64_t rows{}; ///< Signed terminal rows; converted using the accepted cell height.
  std::int64_t x{};    ///< Signed horizontal pixels for explicit pan commands.
  std::int64_t y{};    ///< Signed vertical pixels for explicit pan commands.
};

/** @brief Coalesce input without retaining page sources, placements, or callbacks. */
class FixedPageScrollQueue {
public:
  /** @param rows Signed logical rows; extreme bursts saturate at the queue bound. */
  void addRows(std::int64_t rows) noexcept {
    if (!boundaryPending_) {
      intent_.rows = accumulate(intent_.rows, rows, MAX_PENDING_ROWS);
    }
  }

  /** @param x Signed horizontal pixels. @param y Signed vertical pixels. */
  void addPan(std::int64_t x, std::int64_t y) noexcept {
    if (!boundaryPending_) {
      intent_.x = accumulate(intent_.x, x, MAX_PENDING_PIXELS);
      intent_.y = accumulate(intent_.y, y, MAX_PENDING_PIXELS);
    }
  }

  /** @param geometryCurrent True only for the accepted current resource/settings/viewport.
   * @return Coalesced intent exactly once, or zero values while geometry is unqualified.
   */
  FixedPageScrollIntent take(bool geometryCurrent) noexcept {
    if (!geometryCurrent || boundaryPending_) {
      return {};
    }

    return std::exchange(intent_, {});
  }

  /** @brief End a burst at its first page/spread boundary; surplus cannot skip the target. */
  void beginBoundary() noexcept {
    intent_ = {};
    boundaryPending_ = true;
  }

  /** @brief Allow fresh input after the target page and any bottom restoration commit. */
  void acceptBoundary() noexcept {
    boundaryPending_ = false;
  }

  /** @brief Discard intent at an explicit navigation or presentation-context change. */
  void clear() noexcept {
    intent_ = {};
    boundaryPending_ = false;
  }

private:
  static constexpr std::int64_t MAX_PENDING_ROWS = 4096;
  static constexpr std::int64_t MAX_PENDING_PIXELS = 65536;

  static std::int64_t accumulate(std::int64_t previous, std::int64_t value, std::int64_t limit) noexcept {
    return std::clamp(previous + std::clamp(value, -limit, limit), -limit, limit);
  }

  FixedPageScrollIntent intent_;
  bool boundaryPending_{};
};
} // namespace reader
