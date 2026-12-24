// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <array>
#include <string_view>
#include <utility>
#include <cstdlib>
#include <iostream>
#include <reader_math/reader_math.hpp>
#include <reader_plot_math/reader_plot_math.hpp>
#include <string>

namespace subject = reader_plot_math;

void check(bool value, const char *message) {
  if (!value) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

int main() {
  auto budget = portals::SourceBudget::create({.maxBytes = 16 * 1024 * 1024});
  check(budget.has_value(), "budget");
  auto font = portals::drawing::Font::builtinSerif(*budget);
  check(font.has_value(), "font");
  portals::RasterOptions ro;
  ro.budget = *budget;
  auto raster = portals::RasterContext::create(ro);
  check(raster.has_value(), "raster");
  reader_plots::Options options;
  options.maxWidth = 300;
  const portals::drawing::Color background{3, 5, 7};

  for (double fontHeight : {18.0, 24.0}) {
    options.fontHeight = fontHeight;
    for (auto kind : {reader_plots::Function::RECIPROCAL_QUADRATIC, reader_plots::Function::SINE}) {
      auto prepared = subject::prepareFunctionPlot({-6, 6, kind}, *font, *budget, options);
      check(prepared.has_value(), "prepared mathematical plot");
      auto image = prepared->scene.render(*raster, prepared->extent, background);
      check(image.has_value(), "composed raster");
      reader_math::Options math;
      math.fontHeight = options.fontHeight;
      math.maxWidth = options.maxWidth - 16;
      math.maxHeight = options.maxHeight - 16;
      math.foreground = options.foreground;
      const auto formulaSource = kind == reader_plots::Function::SINE ? R"(y=\sin(x))" : R"(y=\frac{1}{1+x^2})";
      auto label = reader_math::prepareFormula(formulaSource, *font, *budget, math);
      check(label.has_value(), "independent math label");
      auto expected = label->scene.render(*raster, label->extent, background);
      check(expected.has_value(), "independent label raster");
      const auto actualPixels = image->pixels(), expectedPixels = expected->pixels();

      for (int y = 0; y < label->extent.height; ++y) {
        const auto actualRow = static_cast<std::size_t>(y + 8) * image->stride() + 8 * 3;
        const auto expectedRow = static_cast<std::size_t>(y) * expected->stride();
        check(std::equal(expectedPixels.begin() + expectedRow,
                         expectedPixels.begin() + expectedRow + expected->stride(), actualPixels.begin() + actualRow),
              "plot header equals the actual math-component pixels");
      }

      portals::RasterOptions tight;
      tight.budget = *budget;
      const auto frameBytes = static_cast<std::size_t>(prepared->extent.width) * prepared->extent.height * 3;
      const auto titleBytes = static_cast<std::size_t>(label->extent.width) * label->extent.height * 3;
      tight.max_resource_bytes = frameBytes;
      tight.max_resident_bytes = frameBytes * 2 + titleBytes / 2;
      auto limited = portals::RasterContext::create(tight);
      check(limited.has_value(), "limited composition domain");
      auto denied = prepared->scene.render(*limited, prepared->extent, background);
      check(!denied && denied.error() == subject::Error::WOULD_BLOCK, "all simultaneous composition buffers admitted");
      check(limited->usage().resources == 0 && limited->usage().resident_bytes == 0,
            "failed composition releases temporaries");
      std::stop_source cancel;
      cancel.request_stop();
      auto stopped = prepared->scene.render(*raster, prepared->extent, background, cancel.get_token());
      check(!stopped && stopped.error() == subject::Error::CANCELLED, "composition cancellation");
      check(!prepared->scene.render(*raster, {prepared->extent.width + 1, prepared->extent.height}, background),
            "composition rejects a different extent");
    }
  }
  for (auto source : {"y=cos(x)", "y=tan(x)\nx=-3,3", "y=sqrt(x)\nx=-1,4", "y=abs(x)", "y=exp(x)\nx=-2,2",
                      "y=log(x)\nx=-1,4", "y=1/(x-0.125)\nx=-2,2"}) {
    auto spec = reader_plots::parsePlot(source);
    check(spec.has_value(), "expression title parsed");
    auto prepared = subject::prepareFunctionPlot(*spec, *font, *budget, options);
    check(prepared.has_value(), "expression title prepared at narrow width and live font24");
    check(prepared->scene.render(*raster, prepared->extent, background).has_value(), "expression title raster");
  }
  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                              portals::drawing::Font::builtinMono}) {
    auto selected = factory(*budget);

    check(selected.has_value(), "selected math face");

    for (const bool dark : {false, true}) {
      reader_math::Options math;

      math.maxWidth = 300;
      math.fontHeight = 24;
      math.foreground = dark ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};

      const auto surface = dark ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};

      for (const auto input : {R"(\frac{1}{1+x^2})", R"(\prescript{a}{b}{X}_c^d)",
                                R"(\int_{-\infty}^{\infty}\frac{1}{1+x^2}\,dx=\pi)"}) {
        auto prepared = reader_math::prepareFormula(input, *selected, *budget, math);

        check(prepared.has_value() && prepared->extent.width <= 300, "narrow fractions, corners and integral with every face");
        check(prepared->scene.render(*raster, prepared->extent, surface).has_value(), "both palettes with every math face");
      }
    }
  }

  // Compare generated expression titles with an independently prepared math scene.
  auto expressionLabels = portals::drawing::Font::builtinMono(*budget);
  auto expressionFont = portals::drawing::Font::builtinSans(*budget);

  check(expressionLabels.has_value() && expressionFont.has_value(), "expression fonts");

  constexpr std::array<std::pair<std::string_view, std::string_view>, 3> expressionTitles{{
    {"y=sin(x)+cos(x)/2", R"(y=\sin(x)+\frac{\cos(x)}{2})"},
    {"y=1/(2+x^2)\nx=-3,3", R"(y=\frac{1}{2+x^{2}})"},
    {"y=abs(x)+sqrt(x)\nx=0,4", "y=abs(x)+sqrt(x)"}
  }};

  for (const auto &[source, formula] : expressionTitles) {
    auto expression = reader_plots::parsePlot(source);

    check(expression.has_value() && expression->function == reader_plots::Function::EXPRESSION,
          "expression title fixture");

    auto serialized = expression->expression.math();

    check(serialized.has_value() && serialized->view() == formula.substr(2),
          "generated expression title retains independently specified mathematical meaning");
    reader_math::Options mathOptions;

    mathOptions.fontHeight = options.fontHeight;
    mathOptions.maxWidth = options.maxWidth - 16;
    mathOptions.maxHeight = options.maxHeight - 16;
    mathOptions.foreground = options.foreground;

    auto expected = reader_math::prepareFormula(formula, *expressionFont, *budget, mathOptions);
    auto actual = subject::prepareFunctionPlot(*expression, *expressionLabels, *expressionFont, *budget, options);

    check(expected.has_value() && actual.has_value(), "independent expression title preparation");

    auto titleRaster = expected->scene.render(*raster, expected->extent, background);
    auto plotRaster = actual->scene.render(*raster, actual->extent, background);

    check(titleRaster.has_value() && plotRaster.has_value(), "expression title raster");
    check(expected->extent.width + 16 <= plotRaster->extent().width &&
              expected->extent.height + 16 <= plotRaster->extent().height,
          "composed raster contains the expected title before pixel comparison");

    for (int y = 0; y < expected->extent.height; ++y) {
      const auto sourceRow = static_cast<std::size_t>(y) * titleRaster->stride();
      const auto targetRow = static_cast<std::size_t>(y + 8) * plotRaster->stride() + 8 * 3;

      check(std::equal(titleRaster->pixels().begin() + sourceRow,
                       titleRaster->pixels().begin() + sourceRow + titleRaster->stride(),
                       plotRaster->pixels().begin() + targetRow),
            "expression title uses selected math font pixels");
    }
  }

  std::string deepTitle = "x";

  for (int depth = 0; depth < 12; ++depth)
    deepTitle = "sin(" + deepTitle + ")";

  auto longSpec = reader_plots::parsePlot("y=" + deepTitle);

  check(longSpec.has_value(), "valid nested expression before title geometry limit");

  auto longTitle = subject::prepareFunctionPlot(*longSpec, *expressionLabels, *expressionFont, *budget, options);

  check(!longTitle && longTitle.error() == subject::Error::LIMIT,
        "oversized generated title is explicit fallback, never an axes-only success");

  auto labels = portals::drawing::Font::builtinMono(*budget);
  auto formulas = portals::drawing::Font::builtinSans(*budget);

  check(labels.has_value() && formulas.has_value(), "independent plot faces");

  auto split = subject::prepareFunctionPlot({-6, 6, reader_plots::Function::RECIPROCAL_QUADRATIC}, *labels, *formulas,
                                            *budget, options);

  check(split.has_value(), "split-font mathematical plot");

  reader_math::Options math;

  math.fontHeight = options.fontHeight;
  math.maxWidth = options.maxWidth - 16;
  math.maxHeight = options.maxHeight - 16;
  math.foreground = options.foreground;

  auto title = reader_math::prepareFormula(R"(y=\frac{1}{1+x^2})", *formulas, *budget, math);

  check(title.has_value(), "independent Sans mathematical title");

  auto expectedTitle = title->scene.render(*raster, title->extent, background);
  auto composed = split->scene.render(*raster, split->extent, background);

  check(expectedTitle.has_value() && composed.has_value(), "split-font pixels");

  for (int y = 0; y < title->extent.height; ++y) {
    const auto row = static_cast<std::size_t>(y) * expectedTitle->stride();
    const auto target = static_cast<std::size_t>(y + 8) * composed->stride() + 8 * 3;

    check(std::equal(expectedTitle->pixels().begin() + row,
                     expectedTitle->pixels().begin() + row + expectedTitle->stride(),
                     composed->pixels().begin() + target),
          "mathematical title uses formula font rather than ordinary label font");
  }

  labels = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  formulas = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  check(split->scene.render(*raster, split->extent, background).has_value(), "split scene retains both face leases");

  std::string caption = "Owned footer";
  options.caption = caption;
  auto owned = subject::prepareFunctionPlot({-6, 6, reader_plots::Function::SINE}, *font, *budget, options);
  check(owned.has_value(), "owned composition");
  caption.clear();
  caption.shrink_to_fit();
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  check(owned->scene.render(*raster, owned->extent, background).has_value(), "composition owns labels and font leases");
  subject::Scene empty;
  check(!empty.render(*raster, {300, 240}, background), "empty composition rejected");
  std::cout << "Plot/math composition checks passed\n";
}
