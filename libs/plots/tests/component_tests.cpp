// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <reader_plots/reader_plots.hpp>
#include <string>
#include <vector>

namespace subject = reader_plots;

void check(bool value, const char *message) {
  if (!value) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

int main() {
  auto parsed = subject::parsePlot("y = 1/(1+x^2)\nx = -6, 6\n");
  check(parsed && parsed->xMin == -6 && parsed->xMax == 6, "bounded plot frontend");
  for (auto source :
       {"", "x=-6,6", "y=1/(1+x^2)\nx=6,-6", "y=1/(1+x^2)\nx=nan,6", "y=1/(1+x^2)\nx=0,inf", "y=1/(1+x^2)\nx=0,1001",
        "y=1/(1+x^2)\nx=0,1,2", "y=1/(1+x^2)\nx=-6,6\nx=-4,4", "y=1/(1+x^2)\ny=1/(1+x^2)"})
    check(!subject::parsePlot(source), "invalid/duplicate/missing plot input");

  auto unsupported = subject::parsePlot("y=unknown(x)");
  check(!unsupported && unsupported.error() == subject::Error::UNSUPPORTED, "unsupported expression stays source");
  const auto sine = subject::parsePlot("y=sin(x)\nx=-6,6");
  check(sine && sine->function == subject::Function::SINE, "sine frontend kind");
  check(!subject::parsePlot("y=sin(x)\ny=1/(1+x^2)"), "mixed duplicate functions");
  check(!subject::parsePlot("y=1/(1+x^2)", 4), "input cap");
  check(!subject::parsePlot("y=1/(1+x^2)", 0), "zero input cap");

  auto budget = portals::SourceBudget::create();
  check(budget.has_value(), "budget");
  auto font = portals::drawing::Font::builtinSerif(*budget);
  check(font.has_value(), "font");
  portals::RasterOptions ro;
  ro.budget = *budget;
  auto raster = portals::RasterContext::create(ro);
  check(raster.has_value(), "raster");
  std::array<subject::Point, 3> points{{{-1, 0.5}, {0, 1}, {1, 0.5}}};
  subject::Options options;
  options.maxWidth = 300;
  options.curve = {220, 70, 70};
  options.fill = {30, 120, 70};

  auto image = [&](const subject::Prepared &prepared) {
    auto result = prepared.scene.render(*raster, prepared.extent, {3, 5, 7});
    check(result.has_value(), "plot raster");

    return *result;
  };
  auto countColor = [](const portals::RasterImage &result, portals::drawing::Color color) {
    std::size_t count = 0;
    const auto pixels = result.pixels();

    for (std::size_t i = 0; i < pixels.size(); i += 3)
      count += pixels[i] == color.red && pixels[i + 1] == color.green && pixels[i + 2] == color.blue;

    return count;
  };

  for (int width : {240, 300, 720}) {
    options.maxWidth = width;
    auto prepared = subject::prepareFunctionPlot(*parsed, *font, *budget, options);
    check(prepared && prepared->extent.width == width && prepared->extent.height <= options.maxHeight,
          "adaptive extent");
    auto output = image(*prepared);
    check(countColor(output, options.fill) > 500, "visible shaded area");
    check(countColor(output, options.curve) > 40, "visible computed curve");
    auto pixels = output.pixels();

    for (int y = 0; y < output.extent().height; ++y) {
      for (int x : {0, output.extent().width - 1}) {
        const auto at = static_cast<std::size_t>(y * output.extent().width + x) * 3;
        check(pixels[at] == 3 && pixels[at + 1] == 5 && pixels[at + 2] == 7, "plot keeps horizontal edge padding");
      }
    }
  }

  options.maxWidth = 300;
  const auto sinePlot = subject::prepareFunctionPlot(*sine, *font, *budget, options);
  check(sinePlot.has_value(), "sine with positive and negative values");
  auto sineImage = image(*sinePlot);
  const auto sinePixels = sineImage.pixels();
  const int zeroY =
    static_cast<int>((8 + options.fontHeight * 2.5 + sineImage.extent().height - 8 - options.fontHeight * 4) / 2);
  std::size_t above = 0, below = 0;

  for (int y = 0; y < sineImage.extent().height; ++y) {
    for (int x = 0; x < sineImage.extent().width; ++x) {
      const auto at = static_cast<std::size_t>(y * sineImage.extent().width + x) * 3;
      const bool fill = sinePixels[at] == options.fill.red && sinePixels[at + 1] == options.fill.green &&
                        sinePixels[at + 2] == options.fill.blue;
      above += fill && y < zeroY;
      below += fill && y > zeroY;
    }
  }

  check(above > 100 && below > 100, "sine fill occupies both sides of the zero axis");
  for (auto source : {"y=cos(x)", "y=tan(x)\nx=-3,3", "y=sqrt(x)\nx=-1,4", "y=abs(x)", "y=exp(x)\nx=-2,2",
                      "y=log(x)\nx=-1,4", "y=sin(x)+cos(x)/2", "y=1/(x-0.125)\nx=-2,2"}) {
    auto expression = subject::parsePlot(source);
    check(expression && expression->function == subject::Function::EXPRESSION, "compiled expression plot");
    auto rendered = subject::prepareFunctionPlot(*expression, *font, *budget, options);
    check(rendered.has_value(), "expression domains and discontinuities render");
    image(*rendered);
  }
  check(!subject::parsePlot("y=s in(x)"), "function token boundary preserved");
  check(!subject::parsePlot("y=1 2"), "number token boundary preserved");
  for (auto source : {"y=1/sin(x)\nx=0.5,1", "y=1/cos(x)\nx=-0.5,0.5"}) {
    auto spec = subject::parsePlot(source);
    check(spec.has_value(), "ordinary trigonometric composition parsed");
    auto prepared = subject::prepareFunctionPlot(*spec, *font, *budget, options);
    check(prepared.has_value(), "ordinary trigonometric composition has certified segments");
    check(countColor(image(*prepared), options.curve) > 10, "ordinary composition has visible curve pixels");
  }
  auto unresolved = subject::parsePlot("y=1/(sin(100000*x)+0.5)\nx=-1,1");
  check(unresolved.has_value(), "unresolved high-frequency expression parsed");
  auto noCurve = subject::prepareFunctionPlot(*unresolved, *font, *budget, options);
  check(!noCurve && noCurve.error() == subject::Error::UNSUPPORTED, "no successful axes-only expression result");
  auto overflowArea = subject::parsePlot("y=1e308");
  check(overflowArea.has_value(), "finite high-magnitude expression");
  const auto rejectedArea = subject::prepareFunctionPlot(*overflowArea, *font, *budget, options);
  check(!rejectedArea && rejectedArea.error() == subject::Error::LIMIT, "area overflow never publishes inf caption");
  auto emptyDomain = subject::parsePlot("y=sqrt(-1)");
  check(emptyDomain && !subject::prepareFunctionPlot(*emptyDomain, *font, *budget, options), "empty domain fallback");
  std::array<subject::Point, 2> separated{{{-1, -1, false}, {1, 1, true}}};
  auto separatedPlot = subject::preparePlot(separated, {-1, 1, -1.1, 1.1}, *font, *budget, options);
  check(separatedPlot.has_value(), "separated points retain owning plot");
  auto separatedImage = image(*separatedPlot);
  check(countColor(separatedImage, options.curve) == 0 && countColor(separatedImage, options.fill) == 0,
        "domain gaps have neither connecting line nor extrapolated fill");
  auto invalidFunction = *sine;
  invalidFunction.function = static_cast<subject::Function>(99);
  const auto invalidKind = subject::prepareFunctionPlot(invalidFunction, *font, *budget, options);
  check(!invalidKind && invalidKind.error() == subject::Error::INVALID_INPUT, "unknown function enum rejected");
  auto invalidHeader = options;
  invalidHeader.headerHeight = -1;
  check(!subject::prepareFunctionPlot(*sine, *font, *budget, invalidHeader), "negative header band rejected");
  invalidHeader.headerHeight = options.maxHeight + 1;
  check(!subject::prepareFunctionPlot(*sine, *font, *budget, invalidHeader), "oversized header band rejected");
  const auto sparseSine = subject::prepareFunctionPlot({-1000, 1000, subject::Function::SINE}, *font, *budget, options);
  check(!sparseSine && sparseSine.error() == subject::Error::LIMIT, "periodic aliasing rejected at fixed sample cap");

  options.maxWidth = 300;
  options.shade = false;
  auto unfilled = subject::preparePlot(points, {-1, 1, 0, 1.1}, *font, *budget, options);
  check(unfilled && countColor(image(*unfilled), options.fill) == 0, "fill is optional");
  options.shade = true;
  std::array<subject::Point, 3> partial{{{-0.5, 0.5}, {0, 1}, {0.5, 0.5}}};
  auto partialPlot = subject::preparePlot(partial, {-1, 1, 0, 1.1}, *font, *budget, options);
  check(partialPlot.has_value(), "partial data interval");
  auto partialImage = image(*partialPlot);
  const auto partialPixels = partialImage.pixels();

  for (int y = 0; y < partialImage.extent().height; ++y) {
    for (int x = 0; x < partialImage.extent().width / 4; ++x) {
      const auto at = static_cast<std::size_t>(y * partialImage.extent().width + x) * 3;
      check(!(partialPixels[at] == options.fill.red && partialPixels[at + 1] == options.fill.green &&
              partialPixels[at + 2] == options.fill.blue),
            "no extrapolated fill outside supplied points");
    }
  }

  std::array<subject::Point, 2> huge{{{0, 0}, {1e200, 1e200}}};
  auto hugePlot = subject::preparePlot(huge, {0, 1e200, 0, 1e200}, *font, *budget);
  check(hugePlot.has_value(), "normalised interpolation avoids finite-coordinate product overflow");
  image(*hugePlot);
  auto invalid = points;
  invalid[1].x = invalid[0].x;
  check(!subject::preparePlot(invalid, {-1, 1, 0, 1.1}, *font, *budget), "duplicate point x");
  invalid = points;
  invalid[1].y = std::numeric_limits<double>::quiet_NaN();
  check(!subject::preparePlot(invalid, {-1, 1, 0, 1.1}, *font, *budget), "nonfinite point");
  check(!subject::preparePlot(points, {1, -1, 0, 1.1}, *font, *budget), "reversed bounds");
  check(!subject::preparePlot(points, {-1, 1, 0.6, 1.1}, *font, *budget), "out-of-range point or zero baseline");
  auto limited = options;
  limited.maxPoints = 2;
  check(!subject::preparePlot(points, {-1, 1, 0, 1.1}, *font, *budget, limited), "point cap");
  limited = options;
  limited.maxWidth = 100;
  check(!subject::prepareFunctionPlot(*parsed, *font, *budget, limited), "too narrow fallback");
  std::stop_source cancelled;
  cancelled.request_stop();
  const auto stopped = subject::prepareFunctionPlot(*parsed, *font, *budget, options, cancelled.get_token());
  check(!stopped && stopped.error() == subject::Error::CANCELLED, "preparation cancellation");
  portals::SourceBudgetOptions tight;
  tight.maxBytes = portals::SourceBudget::ROOT_METADATA_BYTES + 1;
  auto small = portals::SourceBudget::create(tight);
  check(small.has_value(), "small root");
  const auto denied = subject::prepareFunctionPlot(*parsed, *font, *small, options);
  check(!denied && denied.error() == subject::Error::WOULD_BLOCK, "admission error retains typed cause");

  std::vector<subject::Point> owned(points.begin(), points.end());
  std::string title = "Owned sampled curve";
  options.title = title;
  auto retained = subject::preparePlot(owned, {-1, 1, 0, 1.1}, *font, *budget, options);
  check(retained.has_value(), "retained scene");
  owned.clear();
  owned.shrink_to_fit();
  title.clear();
  title.shrink_to_fit();
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  image(*retained);
  check(!retained->scene.render(*raster, retained->extent, {0, 0, 0}, cancelled.get_token()), "render cancellation");
  std::cout << "Plot component checks passed\n";
}
