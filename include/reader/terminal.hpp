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
  portals::CellRect cells; ///< Absolute bounding cells inside the document viewport.
  std::shared_ptr<const std::string> payload; ///< Complete owning DCS ending in ST; no UI borrows.
};
/** @brief Immutable raster observation matching one prepared Portals cell frame. */
struct RasterFrame {
  std::vector<RasterPlacement> images; ///< Fully clipped, non-overlapping image tiles.
  portals::CellStyle background; ///< Style used to clear prior image cells before the new cell diff.
  std::uint64_t revision{}; ///< Reader presentation generation, not transport commitment.
};
/** @brief Resource bounds of the Reader-owned output decorator. */
struct MixedLimits {
  std::size_t maxFrameBytes{32 * 1024 * 1024}; ///< Total encoded prefix/cells/SIXEL/suffix bytes.
  std::size_t maxImageTiles{64}; ///< Maximum prepared image placements.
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
  std::expected<void, portals::TerminalError> submit(std::string bytes) override;
  portals::TerminalWrite flush(portals::TerminalDeadline deadline, std::stop_token stop) override;
  portals::TerminalRead read(portals::TerminalDeadline deadline, std::stop_token stop) override;
  std::expected<portals::CellSize, portals::TerminalError> size() const override;
  std::expected<void, portals::TerminalError> close() noexcept override;
  portals::PointerCaptureCapabilities pointerCaptureCapabilities() const noexcept override;
  bool terminalReports() const noexcept override;
  std::expected<void, portals::TerminalError> protocol(const portals::InputProtocolEvent &report) override;
  std::expected<void, portals::TerminalError> pointerMetrics(bool usable) override;
private:
  struct State;
  std::unique_ptr<State> state_;
};
/** @brief Options for the native Reader session. */
struct ReaderTerminalOptions {
  std::optional<PixelSize> cell; ///< Explicit override; otherwise query CSI16t before the Portals run.
  MixedLimits mixed; ///< Aggregate output caps.
};
/** @param options Native graphic geometry/limits. @return Owning Windows terminal and shared output decorator.
 * Throws ReaderError on setup/query failure; does not open a new desktop window.
 */
std::unique_ptr<MixedTerminal> openReaderTerminal(const ReaderTerminalOptions &options = {});
} // namespace reader
