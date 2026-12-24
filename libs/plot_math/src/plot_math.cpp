// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <cmath>
#include <reader_math/reader_math.hpp>
#include <reader_plot_math/reader_plot_math.hpp>
#include <utility>

namespace reader_plot_math {
namespace {
constexpr int INSET = 8;

Error mapDrawing(portals::drawing::Error error) {
  using E = portals::drawing::Error;

  if (error == E::CANCELLED)
    return Error::CANCELLED;

  if (error == E::WOULD_BLOCK)
    return Error::WOULD_BLOCK;

  if (error == E::ALLOCATION_FAILURE)
    return Error::NO_MEMORY;

  if (error == E::RESOURCE_LIMIT)
    return Error::LIMIT;

  return Error::DRAWING_FAILURE;
}

Error mapMath(reader_math::Error error) {
  using E = reader_math::Error;

  switch (error) {
  case E::INVALID_INPUT:
    return Error::INVALID_INPUT;
  case E::UNSUPPORTED:
    return Error::UNSUPPORTED;
  case E::LIMIT:
    return Error::LIMIT;
  case E::WOULD_BLOCK:
    return Error::WOULD_BLOCK;
  case E::NO_MEMORY:
    return Error::NO_MEMORY;
  case E::CANCELLED:
    return Error::CANCELLED;
  case E::DRAWING_FAILURE:
    return Error::DRAWING_FAILURE;
  }

  return Error::DRAWING_FAILURE;
}

Error mapRaster(portals::RasterError error) {
  using E = portals::RasterErrorKind;

  if (error.kind == E::CANCELLED)
    return Error::CANCELLED;

  if (error.kind == E::ALLOCATION_FAILURE)
    return Error::NO_MEMORY;

  if (error.kind == E::RESOURCE_LIMIT)
    return Error::WOULD_BLOCK;

  if (error.kind == E::WORK_LIMIT)
    return Error::LIMIT;

  return Error::DRAWING_FAILURE;
}
} // namespace

Scene::Scene(portals::drawing::Scene plot, portals::drawing::Scene formula, portals::RasterExtent extent,
             portals::RasterExtent formulaExtent)
    : plot_(std::move(plot)), formula_(std::move(formula)), extent_(extent), formulaExtent_(formulaExtent) {
}

std::expected<portals::RasterImage, Error> Scene::render(const portals::RasterContext &context,
                                                         portals::RasterExtent extent,
                                                         portals::drawing::Color background,
                                                         std::stop_token stop) const {
  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  if (!plot_.valid() || !formula_.valid() || extent != extent_ || extent.width < 1 || extent.width > 1200 ||
      extent.height < 1 || extent.height > 800 || formulaExtent_.width < 1 || formulaExtent_.height < 1 ||
      formulaExtent_.width > extent.width - INSET * 2 || formulaExtent_.height > extent.height - INSET * 2)
    return std::unexpected(Error::INVALID_INPUT);

  auto plot = plot_.render(context, extent, background, stop);

  if (!plot)
    return std::unexpected(mapDrawing(plot.error()));

  auto formula = formula_.render(context, formulaExtent_, background, stop);

  if (!formula)
    return std::unexpected(mapDrawing(formula.error()));

  auto output = context.makeBuffer(extent);

  if (!output)
    return std::unexpected(mapRaster(output.error()));

  const auto source = plot->pixels();
  auto destination = output->pixels();
  const auto stride = plot->stride();

  for (int y = 0; y < extent.height; ++y) {
    if (stop.stop_requested())
      return std::unexpected(Error::CANCELLED);

    const auto offset = static_cast<std::size_t>(y) * stride;
    std::copy_n(source.begin() + offset, stride, destination.begin() + offset);
  }

  const auto label = formula->pixels();
  const auto labelStride = formula->stride();

  for (int y = 0; y < formulaExtent_.height; ++y) {
    if (stop.stop_requested())
      return std::unexpected(Error::CANCELLED);

    const auto sourceOffset = static_cast<std::size_t>(y) * labelStride;
    const auto targetOffset = static_cast<std::size_t>(y + INSET) * stride + INSET * 3;
    std::copy_n(label.begin() + sourceOffset, labelStride, destination.begin() + targetOffset);
  }

  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  auto sealed = std::move(*output).seal();

  if (!sealed)
    return std::unexpected(mapRaster(sealed.error()));

  return std::move(*sealed);
}

std::expected<Prepared, Error> prepareFunctionPlot(reader_plots::FunctionPlot plot, const portals::drawing::Font &font,
                                                   std::shared_ptr<portals::SourceBudget> budget,
                                                   reader_plots::Options options, std::stop_token stop) {
  return prepareFunctionPlot(plot, font, font, std::move(budget), options, stop);
}

std::expected<Prepared, Error> prepareFunctionPlot(reader_plots::FunctionPlot plot,
                                                   const portals::drawing::Font &labelFont,
                                                   const portals::drawing::Font &formulaFont,
                                                   std::shared_ptr<portals::SourceBudget> budget,
                                                   reader_plots::Options options, std::stop_token stop) {
  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  if (!budget || !labelFont.valid() || !formulaFont.valid() || options.maxWidth < 160 || options.maxWidth > 1200 ||
      options.maxHeight < 180 || options.maxHeight > 800 || !std::isfinite(options.fontHeight) ||
      options.fontHeight < 8 || options.fontHeight > 48)
    return std::unexpected(Error::LIMIT);

  reader_math::Options math;
  math.fontHeight = options.fontHeight;
  math.maxWidth = options.maxWidth - INSET * 2;
  math.maxHeight = options.maxHeight - INSET * 2;
  math.foreground = options.foreground;
  std::string_view source;
  reader_expression::MathText expressionTitle;

  switch (plot.function) {
  case reader_plots::Function::RECIPROCAL_QUADRATIC:
    source = R"(y=\frac{1}{1+x^2})";
    break;
  case reader_plots::Function::SINE:
    source = R"(y=\sin(x))";
    break;
  case reader_plots::Function::EXPRESSION: {
    auto title = plot.expression.math();
    if (!title)
      return std::unexpected(title.error() == reader_expression::Error::LIMIT ? Error::LIMIT : Error::INVALID_INPUT);
    // The serialized title is bounded and owned until preparation copies it.
    if (title->size + 2 > title->bytes.size())
      return std::unexpected(Error::LIMIT);
    expressionTitle.bytes[0] = 'y';
    expressionTitle.bytes[1] = '=';
    std::copy_n(title->bytes.begin(), title->size, expressionTitle.bytes.begin() + 2);
    expressionTitle.size = title->size + 2;
    source = expressionTitle.view();
    break;
  }
  default:
    return std::unexpected(Error::INVALID_INPUT);
  }

  auto formula = reader_math::prepareFormula(source, formulaFont, budget, math, stop);

  if (!formula)
    return std::unexpected(mapMath(formula.error()));

  options.showTitle = false;
  options.title = {};
  // Keep a full label row between the formula and the y-axis name. This also
  // prevents a narrow viewport from making the title overlap that axis label.
  options.headerHeight =
    std::max(options.headerHeight, formula->extent.height + static_cast<int>(std::ceil(options.fontHeight)) + 4);
  auto graph = reader_plots::prepareFunctionPlot(plot, labelFont, std::move(budget), options, stop);

  if (!graph)
    return std::unexpected(graph.error());

  const auto extent = graph->extent;

  return Prepared{Scene{std::move(graph->scene), std::move(formula->scene), extent, formula->extent}, extent};
}
} // namespace reader_plot_math
