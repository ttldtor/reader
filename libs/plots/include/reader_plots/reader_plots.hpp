// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <expected>
#include <memory>
#include <portals/drawing.hpp>
#include <reader_expression/reader_expression.hpp>
#include <span>
#include <stop_token>
#include <string_view>

/** @brief Bounded sampled-data plotting through native Drawing scenes. */
namespace reader_plots {
/** @brief Failure without a partially published scene. */
enum class Error {
  INVALID_INPUT,  ///< Invalid coordinates, ordering, bounds or syntax.
  UNSUPPORTED,    ///< Unsupported function or directive.
  LIMIT,          ///< A configured input, geometry, label or point limit was exceeded.
  WOULD_BLOCK,    ///< The shared root could not admit storage.
  NO_MEMORY,      ///< Allocation failed after admission.
  CANCELLED,      ///< Cooperative cancellation was requested.
  DRAWING_FAILURE ///< A drawing/font operation failed.
};

/** @brief One finite point in mathematical coordinates. */
struct Point {
  double x{};         ///< Horizontal data coordinate.
  double y{};         ///< Vertical data coordinate.
  bool breakBefore{}; ///< Start a new curve segment; no line/fill connects to the preceding point.
};

/** @brief Finite increasing axes; differences must also be finite. */
struct Bounds {
  double xMin{-6};  ///< Inclusive horizontal lower bound.
  double xMax{6};   ///< Inclusive horizontal upper bound.
  double yMin{0};   ///< Inclusive vertical lower bound.
  double yMax{1.1}; ///< Inclusive vertical upper bound.
};

/** @brief Supported bounded function frontend. */
enum class Function {
  RECIPROCAL_QUADRATIC, ///< y=1/(1+x^2).
  SINE,                 ///< y=sin(x), with signed values and signed finite area.
  EXPRESSION            ///< Compiled bounded expression; domain gaps break the curve.
};

/** @brief One supported function on a finite interval. */
struct FunctionPlot {
  double xMin{-6}; ///< Lower endpoint within [-1000,1000].
  double xMax{6};  ///< Strictly greater upper endpoint within [-1000,1000].
  Function function{
    Function::RECIPROCAL_QUADRATIC};        ///< Function to evaluate; appended to preserve endpoint aggregates.
  reader_expression::Expression expression; ///< Owning expression, required only for EXPRESSION.
};

/** @brief Output, admission and appearance settings. */
struct Options {
  std::size_t maxPoints{1025}; ///< Point admission limit, from 2 to 4096.
  int maxWidth{720};           ///< Output width in pixels, from 160 to 1200.
  int maxHeight{280};          ///< Maximum height in pixels, from 180 to 800; labels must fit.
  double fontHeight{18};       ///< Label font height in pixels, from 8 to 48.
  bool shade{true};            ///< Shade between the series and zero; zero must lie in the y range.
  portals::drawing::Color foreground{216, 222, 233}; ///< Axes and label color.
  portals::drawing::Color curve{136, 192, 208};      ///< Curve color.
  portals::drawing::Color fill{67, 76, 94};          ///< Opaque area fill color.
  portals::drawing::Color grid{66, 72, 84};          ///< Subtle grid color.
  std::string_view title;                            ///< Optional copied title; at most 512 bytes and must fit.
  std::string_view caption;                          ///< Optional copied footer line; same bounds as title.
  std::string_view annotation;                       ///< Optional second copied footer line; same bounds as title.
  bool showTitle{true}; ///< Paint a plain title; false permits an independently composed formula header.
  int headerHeight{};   ///< Minimum reserved top band in pixels; zero uses the default, at most maxHeight.
};

/** @brief Owned display list retaining copied labels, font leases and credits. */
struct Prepared {
  portals::drawing::Scene scene; ///< Immutable scene with no borrowed data.
  portals::RasterExtent extent;  ///< Required output pixels.
};

/** @brief Parse the bounded experimental plot fence without allocating.
 * @param input Borrowed ASCII source: y=expression, optional x=min,max; spaces are ignored.
 * @param maxInputBytes Positive byte bound, at most 4096.
 * @return Supported finite function interval or a typed error.
 */
std::expected<FunctionPlot, Error> parsePlot(std::string_view input, std::size_t maxInputBytes = 4096);
/** @brief Prepare an axis-labelled piecewise-linear sampled plot without I/O.
 * @param points Borrowed finite points, strictly increasing in x and inside bounds; used only during the call.
 * @param bounds Finite increasing axes with finite spans.
 * @param font Owning trusted font lease on the shared root.
 * @param budget Root charging preparation and the returned scene.
 * @param options Bounded geometry, colors, copied labels and point admission.
 * @param stop Cooperative cancellation.
 * @return Owning scene or error; no point/label view escapes.
 */
std::expected<Prepared, Error> preparePlot(std::span<const Point> points, Bounds bounds,
                                           const portals::drawing::Font &font,
                                           std::shared_ptr<portals::SourceBudget> budget, Options options = {},
                                           std::stop_token stop = {});
/** @brief Sample the selected function, then use the generic sampled-data renderer.
 * @param plot Finite function interval within [-1000,1000].
 * @param font Owning trusted font lease on the shared root.
 * @param budget Root charging sample scratch, preparation and scene storage.
 * @param options Output/appearance settings; empty labels receive function-specific area and baseline defaults.
 * @param stop Cooperative cancellation.
 * @return Owning plot scene or typed error, without retaining sample storage.
 */
std::expected<Prepared, Error> prepareFunctionPlot(FunctionPlot plot, const portals::drawing::Font &font,
                                                   std::shared_ptr<portals::SourceBudget> budget, Options options = {},
                                                   std::stop_token stop = {});
} // namespace reader_plots
