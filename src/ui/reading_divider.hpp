// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <portals/ui.hpp>

#include <algorithm>
#include <optional>

namespace reader {
/** @brief One-cell, nonfocusable decoration confined to the blank inter-page gutter.
 * Prepared on UI outside paint. Retains only geometry/style values, never a frame or source borrow.
 */
class ReadingDivider final : public portals::SizedWidget {
public:
  /** @brief Construct a decoration with no input registration or background work. */
  ReadingDivider() = default;

  /** @param available Offered cell extent. @return One cell wide and the available height. */
  std::expected<portals::CellSize, portals::TreeError> measure(portals::CellSize available) override {
    return portals::CellSize{std::min(1, std::max(0, available.width)), std::max(0, available.height)};
  }

  /** @param area Parent-relative allocation. @return Success after retaining local bounds. */
  std::expected<void, portals::TreeError> arrange(portals::CellRect area) override {
    const auto bounds = portals::CellRect::from({}, area.size());

    if (!bounds)
      return std::unexpected(portals::TreeError::INVALID_GEOMETRY);

    bounds_ = *bounds;

    return {};
  }

  /** @brief Observe the accepted native layout without reading source data.
   * @param viewport Current native reading allocation in surface cells.
   * @param columns Retained frame's effective column count, zero before acceptance.
   * @param rows Retained frame's physical column height.
   * @param preparing Whether a replacement frame is pending.
   * @param failed Whether the last preparation failed.
   * @param style Owning palette-derived line/background style.
   * @param width Validated width policy of the current application.
   * @return True only for a proven two-column allocation. A pending navigation may retain
   * the line at unchanged geometry; resize hides it until the replacement commits.
   */
  std::expected<bool, portals::TreeError> prepare(portals::CellRect viewport, std::uint8_t columns, int rows,
                                                  bool preparing, bool failed, portals::CellStyle style,
                                                  portals::WidthPolicy width) {
    style_ = style;

    if (!line_ || width_ != width) {
      auto line = portals::GraphemeText::from("│", width);

      if (!line)
        return std::unexpected(portals::TreeError::NO_MEMORY);

      if (line->clipPrefix(1).byte_end != line->bytes().size()) {
        accepted_ = {};

        return false;
      }

      line_ = std::move(*line);
      width_ = width;
    }

    if (viewport.empty() || columns != 2 || rows != viewport.size().height || failed) {
      accepted_ = {};

      return false;
    }

    if (preparing) {
      return accepted_ == viewport;
    }

    accepted_ = viewport;

    return true;
  }

  /** @brief Forget accepted geometry when the reading mode/source kind hides this decoration. */
  void reset() noexcept {
    accepted_ = {};
  }

  /** @param context Borrowed synchronous paint sink. @return Command admission success or its typed error. */
  std::expected<void, portals::TreeError> paint(portals::PaintContext &context) override {
    if (!line_)
      return {};

    for (int row = 0; row < bounds_.size().height; ++row) {
      const portals::RenderCommand line = portals::TextCommand{{0, row}, *line_, bounds_, style_};

      if (auto result = context.submit(std::span(&line, 1)); !result) {
        return result;
      }
    }

    return {};
  }

private:
  portals::CellRect bounds_, accepted_;
  portals::CellStyle style_;
  portals::WidthPolicy width_;
  std::optional<portals::GraphemeText> line_;
};
} // namespace reader
