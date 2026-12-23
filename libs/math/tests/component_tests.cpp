// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <reader_math/reader_math.hpp>
#include <stop_token>
#include <string>
namespace subject = reader_math;

void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

int main() {
  auto budget = portals::SourceBudget::create();
  check(budget.has_value(), "budget");
  auto font = portals::drawing::Font::builtinSerif(*budget);
  check(font.has_value(), "font");
  portals::RasterOptions rasterOptions;
  rasterOptions.budget = *budget;
  auto raster = portals::RasterContext::create(rasterOptions);
  check(raster.has_value(), "raster context");
  check(subject::validateFormula("E=mc^{2}", 128, 32).has_value(), "valid grouped script");
  check(!subject::validateFormula("E=mc^{", 128, 32), "unterminated group");
  check(!subject::validateFormula("E=mc^", 128, 32), "missing exponent");
  check(!subject::validateFormula("E=mc^\\frac", 128, 32), "unsupported command");
  check(subject::validateFormula("E=mc^{x^2}", 128, 32).has_value(), "nested script");
  for (const auto *valid : {R"(I_1 = \frac{\pi}{2})", R"(x_1^2)", R"(x^2_1)", R"(\frac{1}{1+\frac{1}{x_2^2}})",
                            R"({ab}_{12}^{n+1})", R"(x_{\frac{1}{2}})", R"(a^{b^{c}})", R"(\infty)", "x\n +\t y"}) {
    check(subject::validateFormula(valid, 4096, 128).has_value(), valid);
  }

  for (const auto *invalid : {"", " ", "^2", "_2", "x_", "x^{}", "x_{", "x_1_2", "x^1^2", "x}", "{}", R"(\frac{1})",
                              R"(\frac{}{2})", R"(\frac{1}{})", R"(\frac{1}{2)", R"(\frac12)"}) {
    const auto result = subject::validateFormula(invalid, 4096, 128);
    check(!result && result.error() == subject::Error::INVALID_INPUT, invalid);
  }

  const auto unknown = subject::validateFormula(R"(\unknown{x})", 4096, 128);
  check(!unknown && unknown.error() == subject::Error::UNSUPPORTED, "typed unsupported command");
  check(subject::validateFormula("x", 1, 2).has_value(), "exact input and node limits");
  const auto nodeLimit = subject::validateFormula("x", 1, 1);
  check(!nodeLimit && nodeLimit.error() == subject::Error::LIMIT, "row counts toward node limit");
  std::string deep(32, '{');
  deep += "x";
  deep.append(32, '}');
  check(subject::validateFormula(deep, 4096, 128).has_value(), "depth boundary");
  deep = "{" + deep + "}";
  const auto depthLimit = subject::validateFormula(deep, 4096, 128);
  check(!depthLimit && depthLimit.error() == subject::Error::LIMIT, "depth limit before stack exhaustion");

  auto render = [&](std::string_view text, subject::Options options = {}) {
    auto formula = subject::prepareFormula(text, *font, *budget, options);
    check(formula.has_value(), "fraction/index preparation");
    check(formula->baseline > 0 && formula->baseline < formula->extent.height, "baseline inside output");
    auto rendered = formula->scene.render(*raster, formula->extent, {0, 0, 0});
    check(rendered.has_value(), "fraction/index raster");
    const auto pixels = rendered->pixels();
    const int width = formula->extent.width, height = formula->extent.height;
    bool painted = false;

    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const auto offset = static_cast<std::size_t>(y * width + x) * 3;
        const bool ink = pixels[offset] || pixels[offset + 1] || pixels[offset + 2];
        painted = painted || ink;
        check(!ink || (x > 0 && y > 0 && x + 1 < width && y + 1 < height), "no ink clipped at output edge");
      }
    }

    check(painted, "nonempty formula");

    return *rendered;
  };

  auto combined = render("x_1^2");
  auto reversed = render("x^2_1");
  check(combined.extent().width == reversed.extent().width && combined.extent().height == reversed.extent().height &&
          std::equal(combined.pixels().begin(), combined.pixels().end(), reversed.pixels().begin()),
        "script source order preserves exact raster");

  auto plainX = subject::prepareFormula("x", *font, *budget);
  auto compactIndices = subject::prepareFormula("x_1^2", *font, *budget);
  auto indexMetrics = font->measure("1", subject::Options{}.fontHeight * 0.65);
  check(plainX && compactIndices && indexMetrics, "compact index metrics");
  check(compactIndices->extent.height < plainX->extent.height + (indexMetrics->inkBottom - indexMetrics->inkTop) +
                                          subject::Options{}.fontHeight * 0.30,
        "paired indices stay close to the base body");
  auto noOperator = subject::prepareFormula(R"(1\frac{1}{2})", *font, *budget);
  auto withPlus = subject::prepareFormula(R"(1+\frac{1}{2})", *font, *budget);
  auto plusMetrics = font->measure("+", subject::Options{}.fontHeight);
  check(noOperator && withPlus && plusMetrics, "operator spacing layouts");
  check(withPlus->extent.width - noOperator->extent.width > plusMetrics->advance + 6,
        "plus has visible space beside the fraction bar");
  auto unary = subject::prepareFormula("-x", *font, *budget);
  auto minusMetrics = font->measure("-", subject::Options{}.fontHeight);
  check(unary && minusMetrics && unary->extent.width - plainX->extent.width < minusMetrics->advance + 3,
        "unary minus has no binary operator padding");

  auto chainedUnary = subject::prepareFormula("--x", *font, *budget);
  check(chainedUnary && chainedUnary->extent.width - plainX->extent.width < 2 * minusMetrics->advance + 3,
        "chained unary signs keep prefix spacing");

  for (double size : {4.0, 24.0, 128.0}) {
    subject::Options options;
    options.fontHeight = size;
    render(R"(I_1=\frac{\pi}{2})", options);
    render(R"(\frac{1}{1+\frac{1}{x_2^2}})", options);
    render(R"(x_{\frac{1}{2}}^{\frac{3}{4}})", options);
  }

  auto fraction = subject::prepareFormula(R"(\frac{1}{2})", *font, *budget);
  auto single = subject::prepareFormula("1", *font, *budget);
  check(fraction && single && fraction->extent.height > single->extent.height,
        "fraction has numerator and denominator");
  subject::Options heightLimit;
  heightLimit.maxHeight = single->extent.height;
  const auto tooTall = subject::prepareFormula(R"(\frac{1}{2})", *font, *budget, heightLimit);
  check(!tooTall && tooTall.error() == subject::Error::LIMIT, "fraction height limit");
  subject::Options widthLimit;
  widthLimit.maxWidth = 1;
  const auto tooWide = subject::prepareFormula(R"(\frac{1}{2})", *font, *budget, widthLimit);
  check(!tooWide && tooWide.error() == subject::Error::LIMIT, "fraction width limit");

  std::string source = "E=mc^2";
  auto prepared = subject::prepareFormula(source, *font, *budget);
  check(prepared.has_value() && prepared->baseline > 0, "formula layout");
  auto plain = subject::prepareFormula("E=mc2", *font, *budget);
  check(plain.has_value() && prepared->extent.height > plain->extent.height, "script rises above baseline");
  subject::Options tiny;
  tiny.maxWidth = 1;
  check(!subject::prepareFormula("E=mc^2", *font, *budget, tiny), "width limit");
  std::stop_source stopPrepare;
  stopPrepare.request_stop();
  check(!subject::prepareFormula("E=mc^2", *font, *budget, {}, stopPrepare.get_token()), "preparation cancellation");
  portals::SourceBudgetOptions limitedOptions;
  limitedOptions.maxBytes = portals::SourceBudget::ROOT_METADATA_BYTES + 1;
  auto limited = portals::SourceBudget::create(limitedOptions);
  check(limited.has_value(), "small budget");
  check(!subject::prepareFormula("E=mc^2", *font, *limited), "budget rejection");
  source.clear();
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  auto image = prepared->scene.render(*raster, prepared->extent, {0, 0, 0});
  check(image.has_value(), "scene retains font and source");
  std::stop_source cancelled;
  cancelled.request_stop();
  check(!prepared->scene.render(*raster, prepared->extent, {0, 0, 0}, cancelled.get_token()), "render cancellation");
  std::cout << "component checks passed\n";
}
