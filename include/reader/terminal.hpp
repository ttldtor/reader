// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "layout.hpp"
#include <chrono>
#include <memory>
#include <optional>
#include <portals/application.hpp>
#include <portals/cell_buffer.hpp>

namespace reader {
/** @brief Owning prepared SIXEL placement; every covered cell must be blank in the cell frame. */
struct RasterPlacement {
  portals::CellRect cells;                    ///< Absolute bounding cells inside the document viewport.
  std::shared_ptr<const std::string> payload; ///< Complete owning DCS ending in ST; no UI borrows.
  portals::CellRect opaqueCells;              ///< Absolute fully opaque cells contained in cells; empty means unknown.
};

/** @brief Immutable raster observation matching one prepared Portals cell frame. */
struct RasterFrame {
  std::vector<RasterPlacement> images; ///< Fully clipped, non-overlapping image tiles.
  portals::CellStyle background;       ///< Style used to clear prior image cells before the new cell diff.
  std::uint64_t revision{};            ///< Reader presentation generation, not transport commitment.
  portals::CellSize viewport;          ///< Terminal extent captured with the prepared cell frame.
};

/** @brief Resource bounds of the Reader-owned output decorator. */
struct MixedLimits {
  std::size_t maxFrameBytes{32 * 1024 * 1024}; ///< Total encoded prefix/cells/SIXEL/suffix bytes.
  std::size_t maxImageTiles{64};               ///< Maximum prepared image placements.
};

/** @brief Exclusive Portals terminal decorator preserving logical byte progress through SIXEL output. */
class MixedTerminal final : public portals::ApplicationTerminal {
public:
  /** @param delegate Owning exclusive terminal. @param cell Positive graphic cell dimensions.
   * @param limits Combined transaction caps. No I/O is performed by construction.
   */
  MixedTerminal(std::unique_ptr<portals::ApplicationTerminal> delegate, PixelSize cell, MixedLimits limits = {});
  ~MixedTerminal() override; ///< Close the owned terminal; no exception escapes.
  /** @param frame Prepared immutable raster state matching the next nonempty cell transaction.
   * No I/O; replacing desired state never replaces an accepted pending transaction.
   */
  void setRasterFrame(std::shared_ptr<const RasterFrame> frame) noexcept;
  /** @return Captured graphic cell dimensions; not Win32 font metrics. */
  PixelSize cellSize() const noexcept;
  /** @brief Retain one owning cell transaction plus its prepared raster state.
   * @param bytes Complete logical cell update. @return Success after acceptance or transport rejection. */
  std::expected<void, portals::TerminalError> submit(std::string bytes) override;
  /** @brief Advance the accepted transaction while preserving exact logical cell credit.
   * @param deadline Absolute service deadline. @param stop Cooperative cancellation.
   * @return Logical progress, retained suffix count and original transport outcome. */
  portals::TerminalWrite flush(portals::TerminalDeadline deadline, std::stop_token stop) override;
  /** @brief Service input through the exclusive native owner.
   * @param deadline Absolute service deadline. @param stop Cooperative cancellation.
   * @return Owning native input batch or its original outcome. */
  portals::TerminalRead read(portals::TerminalDeadline deadline, std::stop_token stop) override;
  /** @brief Read the native terminal viewport.
   * @return Nonnegative cell extents or an original native error. */
  std::expected<portals::CellSize, portals::TerminalError> size() const override;
  /** @brief Drain one bounded slice, reset synchronized output when idle and close; idempotent.
   * An uncertain delegate stays the exclusive writer through native close. Windows Terminal's
   * automatic synchronization timeout then provides recovery, without a physical display deadline.
   * @return Original drain, reset or restoration error, otherwise success. */
  std::expected<void, portals::TerminalError> close() noexcept override;
  /** @brief Forward host pointer guarantees without I/O.
   * @return Native owner capabilities. */
  portals::PointerCaptureCapabilities pointerCaptureCapabilities() const noexcept override;
  /** @brief Inspect whether ordered protocol reports are required.
   * @return Native owner report policy. */
  bool terminalReports() const noexcept override;
  /** @brief Forward a report at its ordered input boundary.
   * @param report Owning report borrowed for this call. @return Native transition result. */
  std::expected<void, portals::TerminalError> protocol(const portals::InputProtocolEvent &report) override;
  /** @brief Forward validity of the current stream pixel dimensions.
   * @param usable Whether pixel metrics match the viewport. @return Native transition result. */
  std::expected<void, portals::TerminalError> pointerMetrics(bool usable) override;

private:
  struct State;
  std::unique_ptr<State> state_;
};

/** @brief Options for the native Reader session. */
struct ReaderTerminalOptions {
  std::optional<PixelSize> cell; ///< Explicit override; otherwise query CSI16t before the Portals run.
  MixedLimits mixed;             ///< Aggregate output caps.
};

/** @param options Native graphic geometry/limits. @return Owning Windows or POSIX terminal and shared output
 * decorator. Throws ReaderError on setup/query failure; does not open a new desktop window.
 */
std::unique_ptr<MixedTerminal> openReaderTerminal(const ReaderTerminalOptions &options = {});
} // namespace reader
