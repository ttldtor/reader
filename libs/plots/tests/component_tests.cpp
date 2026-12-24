// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numbers>
#include <reader_plots/reader_plots.hpp>
#include <string>
#include <vector>

namespace subject = reader_plots;

std::string matrixContext;

void check(bool value, const char *message) {
  if (!value) {
    std::cerr << message << '\n';
    if (!matrixContext.empty())
      std::cerr << matrixContext << '\n';
    std::exit(1);
  }
}

namespace {
struct PlotRectangle {
  int left, right, top, bottom, zero;
};

bool hasColor(const portals::RasterImage &image, int x, int y, portals::drawing::Color color) {
  const auto pixels = image.pixels();
  const auto offset = static_cast<std::size_t>(y) * image.stride() + static_cast<std::size_t>(x) * 3;

  return pixels[offset] == color.red && pixels[offset + 1] == color.green && pixels[offset + 2] == color.blue;
}

PlotRectangle locatePlot(const portals::RasterImage &image, const portals::RasterImage &axes,
                         portals::drawing::Color background) {
  PlotRectangle box{image.extent().width, -1, image.extent().height, -1, -1};

  // Grid strokes expose the plotted coordinate rectangle independently of the
  // renderer's private margins, tick formatting and sampled numeric y bounds.
  for (int y = 0; y < image.extent().height; ++y) {
    for (int x = 0; x < image.extent().width; ++x) {
      if (hasColor(image, x, y, background))
        continue;

      box.left = std::min(box.left, x);
      box.right = std::max(box.right, x);
      box.top = std::min(box.top, y);
      box.bottom = std::max(box.bottom, y);
    }
  }

  check(box.right > box.left && box.bottom > box.top, "observable plot grid rectangle");
  int longestAxis = 0;

  for (int y = box.top + 1; y < box.bottom; ++y) {
    int count = 0;

    for (int x = box.left; x <= box.right; ++x)
      count += !hasColor(axes, x, y, background);

    if (count > longestAxis) {
      longestAxis = count;
      box.zero = y;
    }
  }

  check(longestAxis > (box.right - box.left) / 2, "observable horizontal zero axis");

  return box;
}

void parsedDomainRasterMatrix(const std::shared_ptr<portals::SourceBudget> &budget,
                              const portals::RasterContext &raster) {
  const auto initial = budget->usage().bytes;

  struct Span {
    double begin, end;
  };

  struct Case {
    const char *source;
    std::array<double, 2> poles;
    std::size_t poleCount;
    bool partialDomain;
    std::array<Span, 2> coarseOmittedSpans;
  };

  // Hand-authored endpoint pairs for these fixed 17-point uniform fixtures.
  // These pin the current sampler's selected inputs, not a promise that a
  // future adaptive sampler must leave every point of these spans unpainted.
  // No production evaluator, continuity classifier or sampler derives the oracle.
  const std::array cases{
    Case{"y=tan(x)\nx=-3,3",
         {-std::numbers::pi / 2, std::numbers::pi / 2},
         2,
         false,
         std::array<Span, 2>{Span{-1.875, -1.5}, Span{1.5, 1.875}}},
    Case{"y=1/(x-0.125)\nx=-2,2", {0.125, 0}, 1, false, std::array<Span, 2>{Span{0, 0.25}, Span{0, 0}}},
    Case{"y=sqrt(x)\nx=-1,4", {}, 0, true, {}}, Case{"y=log(x)\nx=-1,4", {}, 0, true, {}}};
  constexpr int POLE_SEARCH_RADIUS = 3;
  constexpr int CURVE_SEARCH_RADIUS = 1;
  constexpr int AXIS_CLEARANCE = 3;
  constexpr int ZERO_BAND_HEIGHT = 6;
  constexpr int ENDPOINT_STROKE_GUARD = 3;
  constexpr std::size_t COARSE_POINT_LIMIT = 17;
  constexpr std::size_t DENSE_POINT_LIMIT = subject::Options{}.maxPoints;

  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                             portals::drawing::Font::builtinMono}) {
    auto font = factory(budget);

    check(font.has_value(), "domain matrix font");

    for (const bool dark : {false, true}) {
      const portals::drawing::Color background =
        dark ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};

      for (const int width : {300, 720}) {
        for (const auto pointLimit : {COARSE_POINT_LIMIT, DENSE_POINT_LIMIT}) {
          for (const bool shade : {false, true}) {
            subject::Options options;

            options.maxWidth = width;
            options.maxPoints = pointLimit;
            options.fontHeight = 12;
            options.shade = shade;
            options.foreground = dark ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};
            options.grid = {61, 83, 107};
            options.curve = {220, 70, 70};
            options.fill = {30, 120, 70};

            for (const auto &item : cases) {
              matrixContext = std::string(item.source) + " font=" +
                              (factory == portals::drawing::Font::builtinSerif  ? "Serif"
                               : factory == portals::drawing::Font::builtinSans ? "Sans"
                                                                                : "Mono") +
                              " width=" + std::to_string(width) + " dark=" + std::to_string(dark) +
                              " shade=" + std::to_string(shade) + " point-limit=" + std::to_string(pointLimit);
              const auto plot = subject::parsePlot(item.source);

              check(plot.has_value(), item.source);

              const auto prepared = subject::prepareFunctionPlot(*plot, *font, budget, options);

              check(prepared.has_value(), item.source);

              const auto image = prepared->scene.render(raster, prepared->extent, background);

              check(image.has_value(), item.source);

              // Thin strokes have fractional coverage: exact palette equality can
              // miss an entire grid or a false bridge. Isolate each semantic layer
              // by changing only colors, keeping the same data, bounds and geometry.
              const auto layer = [&](bool grid, bool axes, bool curve, bool fill) {
                auto colors = options;

                colors.grid = grid ? options.grid : background;
                colors.foreground = axes ? options.foreground : background;
                colors.curve = curve ? options.curve : background;
                colors.fill = fill ? options.fill : background;

                const auto scene = subject::prepareFunctionPlot(*plot, *font, budget, colors);

                check(scene.has_value(), "domain isolation scene");

                const auto result = scene->scene.render(raster, scene->extent, background);

                check(result.has_value(), "domain isolation raster");

                return *result;
              };
              const auto gridLayer = layer(true, false, false, false);
              const auto axesLayer = layer(false, true, false, false);
              const auto curveLayer = layer(false, false, true, false);
              const auto fillLayer = layer(false, false, false, true);
              const auto box = locatePlot(gridLayer, axesLayer, background);
              const auto projectX = [&](double value) {
                return box.left + (value - plot->xMin) / (plot->xMax - plot->xMin) * (box.right - box.left);
              };
              std::array<std::size_t, 3> visiblePieces{};
              std::size_t fillPixels = 0;

              for (int y = box.top + 1; y < box.bottom; ++y) {
                for (int x = box.left + 1; x < box.right; ++x) {
                  const bool curve = !hasColor(curveLayer, x, y, background);
                  const bool fill = !hasColor(fillLayer, x, y, background);
                  const double value =
                    plot->xMin + static_cast<double>(x - box.left) / (box.right - box.left) * (plot->xMax - plot->xMin);
                  std::size_t piece = 0;

                  while (piece < item.poleCount && value > item.poles[piece])
                    ++piece;

                  visiblePieces[piece] += curve;
                  fillPixels += fill;

                  // Stay three pixels inside x<0 to allow coordinate rounding
                  // and the finite stroke width at the valid domain boundary.
                  if (item.partialDomain && x < projectX(0) - POLE_SEARCH_RADIUS)
                    check(!curve && !fill, "undefined negative domain has no curve or extrapolated fill");
                }
              }

              for (std::size_t piece = 0; piece <= item.poleCount; ++piece)
                check(visiblePieces[piece] > 5, "every analytically valid piece remains visible");

              check(shade ? fillPixels > 20 : fillPixels == 0, "domain matrix respects optional area fill");

              for (std::size_t i = 0; i < item.poleCount; ++i) {
                if (pointLimit == COARSE_POINT_LIMIT) {
                  const auto span = item.coarseOmittedSpans[i];
                  const int begin = static_cast<int>(std::ceil(projectX(span.begin))) + ENDPOINT_STROKE_GUARD;
                  const int end = static_cast<int>(std::floor(projectX(span.end))) - ENDPOINT_STROKE_GUARD;

                  check(begin <= end, "coarse fixture has a raster-observable omitted interior");

                  // A false chord can cross zero far from the analytic pole.
                  // Inspect the complete omitted interior, in every y row, so
                  // shade=off and unchanged warning text cannot hide that chord.
                  for (int x = begin; x <= end; ++x) {
                    for (int y = box.top + 1; y < box.bottom; ++y)
                      check(hasColor(curveLayer, x, y, background), "coarse omitted span has no connecting curve ink");
                  }
                }

                const int pole = static_cast<int>(std::lround(projectX(item.poles[i])));
                bool emptyFillColumn = false;

                for (int x = pole - POLE_SEARCH_RADIUS; x <= pole + POLE_SEARCH_RADIUS; ++x) {
                  std::size_t fill = 0, grid = 0, axis = 0;

                  for (int y = box.top + 1; y < box.bottom; ++y) {
                    fill += !hasColor(fillLayer, x, y, background);
                    grid += !hasColor(gridLayer, x, y, background);
                    axis += !hasColor(axesLayer, x, y, background);
                  }

                  // A vertical grid/axis stroke may overwrite fill; it must not
                  // masquerade as an omitted sampling interval.
                  const auto interior = static_cast<std::size_t>(box.bottom - box.top - 1);
                  emptyFillColumn = emptyFillColumn || (fill == 0 && grid < interior / 2 && axis < interior / 2);
                }

                // With dense sampling, a skipped strip can be narrower than two
                // raster pixels. Neighboring fractional rectangles may legitimately
                // touch both pixel columns. Coarse public point admission makes the
                // omitted interval wide enough for this stronger raster assertion.
                if (pointLimit == COARSE_POINT_LIMIT && shade)
                  check(emptyFillColumn, "coarsely sampled pole leaves a real unfilled interval");

                // Supplement the full coarse-span assertion with a local
                // analytic-pole check at both densities. Exclude the axis itself,
                // which is painted over the curve; this local band alone does
                // not certify every possible chord across a coarse interval.
                for (int x = pole - CURVE_SEARCH_RADIUS; x <= pole + CURVE_SEARCH_RADIUS; ++x) {
                  for (int delta = AXIS_CLEARANCE; delta <= ZERO_BAND_HEIGHT; ++delta) {
                    for (const int y : {box.zero - delta, box.zero + delta}) {
                      if (y > box.top && y < box.bottom)
                        check(hasColor(curveLayer, x, y, background), "parsed pole has no false near-zero bridge");
                    }
                  }
                }
              }

              auto explicitAnnotation = options;

              explicitAnnotation.annotation = "Unproven spans omitted";

              const auto annotated = subject::prepareFunctionPlot(*plot, *font, budget, explicitAnnotation);

              check(annotated.has_value(), "explicit domain-gap annotation");

              const auto annotatedImage = annotated->scene.render(raster, annotated->extent, background);

              check(annotatedImage.has_value() && annotatedImage->extent() == image->extent() &&
                      std::equal(image->pixels().begin(), image->pixels().end(), annotatedImage->pixels().begin()),
                    "default gap annotation describes omitted spans rather than a whole-domain integral");
            }
          }
        }
      }
    }
  }

  matrixContext.clear();
  check(budget->usage().bytes == initial, "domain matrix releases every temporary face, scene and sample credit");
}
} // namespace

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
  parsedDomainRasterMatrix(*budget, *raster);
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
