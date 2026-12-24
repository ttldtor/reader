// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <reader_plots/reader_plots.hpp>

/** @brief Optional mathematical captions for native sampled plots. */
namespace reader_plot_math {
using Error = reader_plots::Error; ///< Shared plot/integration failure categories.

/** @brief Owning plot/formula scenes with bounded raster composition at an eight-pixel inset. */
class Scene {
public:
  /** @brief Construct an empty, non-renderable composition. */
  Scene() = default;
  /** @brief Retain two owning scenes and their immutable-by-convention layout.
   * @param plot Owned plot with its plain title suppressed and a reserved header band.
   * @param formula Owned formula title to be copied at pixel position (8,8).
   * @param extent Plot/output dimensions; render validates the bounded positive extent.
   * @param formulaExtent Formula dimensions, required to fit inside the output inset.
   */
  Scene(portals::drawing::Scene plot, portals::drawing::Scene formula, portals::RasterExtent extent,
        portals::RasterExtent formulaExtent);
  /** @brief Rasterize and compose complete RGB24 output, with no retained context borrow.
   * @param context Shared output resource domain charging every live raster buffer.
   * @param extent Must exactly match the prepared extent; at most 1200 by 800 pixels.
   * @param background Opaque background used identically by both source scenes.
   * @param stop Cooperative cancellation, checked during scenes and between copied rows.
   * @return Complete immutable image or typed error; temporary rasters are released on failure.
   */
  std::expected<portals::RasterImage, Error> render(const portals::RasterContext &context, portals::RasterExtent extent,
                                                    portals::drawing::Color background,
                                                    std::stop_token stop = {}) const;

private:
  portals::drawing::Scene plot_;
  portals::drawing::Scene formula_;
  portals::RasterExtent extent_{};
  portals::RasterExtent formulaExtent_{};
};

/** @brief Prepared composition retaining copied geometry, labels, fonts and budget credits. */
struct Prepared {
  Scene scene;                  ///< Owning reusable composition.
  portals::RasterExtent extent; ///< Required output pixel dimensions.
};

/** @brief Prepare a function plot and its generated mathematical formula title.
 * @param plot Supported finite function interval.
 * @param font Shared trusted font lease on budget.
 * @param budget Root charging both scenes and all preparation scratch.
 * @param options Plot geometry/colors/footer; its plain title is replaced by the function formula.
 * @param stop Cooperative cancellation.
 * @return Owning composition or error with no partially published output.
 */
std::expected<Prepared, Error> prepareFunctionPlot(reader_plots::FunctionPlot plot, const portals::drawing::Font &font,
                                                   std::shared_ptr<portals::SourceBudget> budget,
                                                   reader_plots::Options options = {}, std::stop_token stop = {});
/** @brief Prepare a plot with independently measured ordinary and mathematical labels.
 * @param plot Supported finite function interval.
 * @param labelFont Trusted face for axes, ticks and plain captions.
 * @param formulaFont Trusted face for the generated mathematical title.
 * @param budget Root charging both scenes and preparation scratch.
 * @param options Plot geometry/colors/footer; its plain title is replaced by the formula.
 * @param stop Cooperative cancellation.
 * @return Owning composition or a typed failure; no font borrow escapes.
 */
std::expected<Prepared, Error> prepareFunctionPlot(reader_plots::FunctionPlot plot,
                                                   const portals::drawing::Font &labelFont,
                                                   const portals::drawing::Font &formulaFont,
                                                   std::shared_ptr<portals::SourceBudget> budget,
                                                   reader_plots::Options options = {}, std::stop_token stop = {});
} // namespace reader_plot_math
