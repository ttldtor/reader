// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <reader_math/reader_math.hpp>
#include <stop_token>
#include <string>
#include <vector>
namespace subject = reader_math;

void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

// These cases compose documented constructs; syntax validation alone is not their oracle.
void complexityMatrix(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  struct Case {
    const char *name;
    const char *source;
  };

  constexpr std::array cases{Case{"atom", "x"},
                             Case{"operators", "a+b=c"},
                             Case{"paired-indices", "x_1^2"},
                             Case{"four-corners", R"(\prescript{14}{6}{C}_i^{n+1})"},
                             Case{"nested-fraction", R"(\frac{1}{1+\frac{1}{x_2^2}})"},
                             Case{"fraction-in-indices", R"(x_{\frac{1}{2}}^{\frac{3}{4}})"},
                             Case{"composed-corners-and-fraction", R"(\prescript{a}{b}{X}_c^d+\frac{1}{1+x^2})"},
                             Case{"bounded-integral", R"(\int_0^{\frac{1}{2}} x^2\,dx)"},
                             Case{"whole-line-integral", R"(\int_{-\infty}^{\infty}\frac{1}{1+x^2}\,dx=\pi)"},
                             Case{"function-in-fraction", R"(\frac{\sin(x)}{1+x^2})"},
                             Case{"square-root", R"(\sqrt{1+x^2})"},
                             Case{"nested-root-fraction", R"(\sqrt{\frac{1}{1+\sqrt{x_2}}})"},
                             Case{"bracket-matrix", R"(\begin{bmatrix}1&x_2\\\frac{1}{2}&\sqrt{y}\end{bmatrix})"},
                             Case{"nested-matrix", R"(\begin{pmatrix}x&\begin{matrix}1\\2\end{matrix}\end{pmatrix})"}};
  std::size_t combinations{};
  const auto initial = budget->usage().bytes;

  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                             portals::drawing::Font::builtinMono}) {
    auto font = factory(budget);

    check(font.has_value(), "matrix face admission");

    for (const double size : {12.0, 24.0, 48.0}) {
      for (const bool dark : {false, true}) {
        const auto surface = dark ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};
        subject::Options options;

        options.fontHeight = size;
        options.maxWidth = 1200;
        options.foreground = dark ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};

        for (const auto &sample : cases) {
          const std::string context = std::string(sample.name) + " at " + std::to_string(size);
          auto wide = subject::prepareFormula(sample.source, *font, budget, options);

          check(wide.has_value(), context.c_str());
          check(wide->baseline > 0 && wide->baseline < wide->extent.height, "matrix baseline stays inside output");

          auto output = wide->scene.render(raster, wide->extent, surface);

          check(output.has_value(), "matrix raster");

          const auto pixels = output->pixels();
          std::size_t ink{};

          for (int y = 0; y < wide->extent.height; ++y) {
            for (int x = 0; x < wide->extent.width; ++x) {
              const auto offset = (static_cast<std::size_t>(y) * wide->extent.width + x) * 3;
              const bool painted = pixels[offset] != surface.red || pixels[offset + 1] != surface.green ||
                                   pixels[offset + 2] != surface.blue;

              ink += painted;
              check(!painted || (x > 0 && y > 0 && x + 1 < wide->extent.width && y + 1 < wide->extent.height),
                    "composed formula ink must not be clipped by its raster edge");
            }
          }

          check(ink > 0, "composed formula has visible glyphs");

          // A formula is indivisible: a narrower viewport either retains the exact
          // measured scene or reports LIMIT, never a successful truncated image.
          for (const int width : {160, 300, 720}) {
            auto narrowOptions = options;

            narrowOptions.maxWidth = width;

            auto narrow = subject::prepareFormula(sample.source, *font, budget, narrowOptions);

            if (wide->extent.width > width) {
              check(!narrow && narrow.error() == subject::Error::LIMIT, "oversized formula remains explicit fallback");
            } else {
              check(narrow.has_value() && narrow->extent == wide->extent,
                    "fitting formula geometry is width invariant");

              auto actual = narrow->scene.render(raster, narrow->extent, surface);

              check(actual.has_value() && std::equal(pixels.begin(), pixels.end(), actual->pixels().begin()),
                    "fitting formula retains exact pixels when viewport narrows");
            }
          }

          ++combinations;
        }

        const auto first = subject::prepareFormula(R"(\prescript{a}{b}{X}_c^d)", *font, budget, options);
        const auto second = subject::prepareFormula(R"(\prescript{a}{b}{X}^d_c)", *font, budget, options);

        check(first.has_value() && second.has_value() && first->extent == second->extent,
              "four-corner source order preserves measured geometry in every face");

        const auto a = first->scene.render(raster, first->extent, surface);
        const auto b = second->scene.render(raster, second->extent, surface);

        check(a.has_value() && b.has_value() && std::equal(a->pixels().begin(), a->pixels().end(), b->pixels().begin()),
              "four-corner source order preserves pixels in every face");
      }
    }
  }

  check(budget->usage().bytes == initial, "formula matrix releases scenes, fonts and raster credits");
  std::cout << "formula complexity matrix: " << combinations << " face/size/palette/case combinations\n";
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
  complexityMatrix(*budget, *raster);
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

  for (const auto *valid :
       {R"(\prescript{a}{b}{X}_c^d)", R"(\prescript{a}{}{X})", R"(\prescript{}{b}{X})", R"(\prescript{}{}{X})",
        R"(\prescript{ }{ }{X})", R"(\prescript{\frac{1}{2}}{n}{X}_i^j)", R"(\prescript{a}{b}{\prescript{c}{d}{X}})"}) {
    check(subject::validateFormula(valid, 4096, 128).has_value(), valid);
  }

  for (const auto *invalid : {R"(\prescript{a}{b}{})", R"(\prescript{a}{b})", R"(\prescript{a}{}{)",
                              R"(\prescript a b X)", R"(\prescript{a}{b}{X}_c_e)", R"(\prescript{{}}{}{X})"}) {
    const auto result = subject::validateFormula(invalid, 4096, 128);
    check(!result && result.error() == subject::Error::INVALID_INPUT, invalid);
  }

  std::string nestedPrescripts = "X";

  for (int depth = 0; depth < 32; ++depth)
    nestedPrescripts = R"(\prescript{}{}{)" + nestedPrescripts + "}";

  check(subject::validateFormula(nestedPrescripts, 4096, 128).has_value(), "prescript depth boundary");
  nestedPrescripts = R"(\prescript{}{}{)" + nestedPrescripts + "}";
  const auto nestedLimit = subject::validateFormula(nestedPrescripts, 4096, 128);
  check(!nestedLimit && nestedLimit.error() == subject::Error::LIMIT, "prescript depth limit");

  for (const auto *valid :
       {R"(\int_{-\infty}^{\infty}\frac{1}{1+x^2}\,dx=\pi)", R"(\int_0^1 x\,dx)", R"(\int^1_0 x\,dx)",
        R"({\int}_0^1 x\,dx)", R"(\int x\,dx)", R"(\int_0 x\,dx)", R"(\int^1 x\,dx)", R"(\infty)"}) {
    check(subject::validateFormula(valid, 4096, 128).has_value(), valid);
  }

  for (const auto *invalid : {R"(\int_)", R"(\int^{})", R"(\int_0_1)", R"(\int^1^2)"}) {
    const auto result = subject::validateFormula(invalid, 4096, 128);
    check(!result && result.error() == subject::Error::INVALID_INPUT, invalid);
  }

  const auto unsupportedLimits = subject::validateFormula(R"(\int\limits_0^1)", 4096, 128);
  check(!unsupportedLimits && unsupportedLimits.error() == subject::Error::UNSUPPORTED,
        "unsupported explicit limits mode remains source");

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

  auto definite = render(R"(\int_0^1 x\,dx)");
  auto definiteReversed = render(R"(\int^1_0 x\,dx)");
  check(definite.extent().width == definiteReversed.extent().width &&
          definite.extent().height == definiteReversed.extent().height &&
          std::equal(definite.pixels().begin(), definite.pixels().end(), definiteReversed.pixels().begin()),
        "integral bound source order preserves exact raster");
  auto integralOnly = subject::prepareFormula(R"(\int)", *font, *budget);
  auto boundedIntegral = subject::prepareFormula(R"(\int_0^1)", *font, *budget);
  check(integralOnly && boundedIntegral && boundedIntegral->extent.height > integralOnly->extent.height,
        "bounds extend above and below the integral");
  subject::Options limitGeometry;
  limitGeometry.fontHeight = 64;
  auto bareSign = subject::prepareFormula(R"(\int)", *font, *budget, limitGeometry);
  auto equalLimits = subject::prepareFormula(R"(\int_0^0)", *font, *budget, limitGeometry);
  check(bareSign && equalLimits, "integral hook geometry");
  auto limitImage = equalLimits->scene.render(*raster, equalLimits->extent, {0, 0, 0});
  check(limitImage.has_value(), "integral hook raster");
  const double upperCut = equalLimits->baseline - bareSign->baseline;
  const double lowerCut = equalLimits->baseline + bareSign->extent.height - bareSign->baseline;
  int upperLeft = equalLimits->extent.width, lowerLeft = equalLimits->extent.width;
  const auto limitPixels = limitImage->pixels();

  for (int y = 0; y < equalLimits->extent.height; ++y) {
    for (int x = 0; x < equalLimits->extent.width; ++x) {
      const auto offset = static_cast<std::size_t>(y * equalLimits->extent.width + x) * 3;

      if (!(limitPixels[offset] || limitPixels[offset + 1] || limitPixels[offset + 2]))
        continue;

      if (y < upperCut)
        upperLeft = std::min(upperLeft, x);

      if (y > lowerCut)
        lowerLeft = std::min(lowerLeft, x);
    }
  }

  check(upperLeft < equalLimits->extent.width && lowerLeft < equalLimits->extent.width,
        "both limits extend beyond the bare sign envelope");
  check(lowerLeft + 2 < upperLeft, "lower bound follows the leftward hook instead of the upper bound column");

  auto naturalSpace = subject::prepareFormula("xdx", *font, *budget);
  auto thinSpace = subject::prepareFormula(R"(x\,dx)", *font, *budget);
  check(naturalSpace && thinSpace && thinSpace->extent.width - naturalSpace->extent.width >= 3 &&
          thinSpace->extent.width - naturalSpace->extent.width <= 5,
        "thinspace advances by one sixth of the default font height");
  const auto commandCap = subject::prepareFormula(R"(\int\int\int\int\int\int)", *font, *budget);
  check(!commandCap && commandCap.error() == subject::Error::LIMIT,
        "curve commands respect the unchanged scene capacity");
  subject::Options integralHeightLimit;
  integralHeightLimit.maxHeight = 1;
  const auto integralTooTall = subject::prepareFormula(R"(\int_0^1)", *font, *budget, integralHeightLimit);
  check(!integralTooTall && integralTooTall.error() == subject::Error::LIMIT, "integral height limit");

  render(R"(y=\sin(x))");
  render(R"(\sin x)");
  render(R"(\cos(x)+\tan(x)+\exp(x)+\log(x))");

  auto bareBase = render("X");
  auto emptyLeft = render(R"(\prescript{}{}{X})");
  check(bareBase.extent().width == emptyLeft.extent().width && bareBase.extent().height == emptyLeft.extent().height &&
          std::equal(bareBase.pixels().begin(), bareBase.pixels().end(), emptyLeft.pixels().begin()),
        "empty prescripts do not displace or resize the base");
  auto emptyWithRight = render(R"(\prescript{}{}{X}_c^d)");
  auto justRight = render("X_c^d");
  check(emptyWithRight.extent().width == justRight.extent().width &&
          emptyWithRight.extent().height == justRight.extent().height &&
          std::equal(emptyWithRight.pixels().begin(), emptyWithRight.pixels().end(), justRight.pixels().begin()),
        "empty prescripts preserve ordinary right indices");
  auto cornerOrder = render(R"(\prescript{a}{b}{X}_c^d)");
  auto reversedCorners = render(R"(\prescript{a}{b}{X}^d_c)");
  check(cornerOrder.extent().width == reversedCorners.extent().width &&
          cornerOrder.extent().height == reversedCorners.extent().height &&
          std::equal(cornerOrder.pixels().begin(), cornerOrder.pixels().end(), reversedCorners.pixels().begin()),
        "four-corner right index order preserves pixels");

  auto checkCornerRows = [&](std::string_view source, bool sameUpper, bool sameLower) {
    subject::Options cornerOptions;
    cornerOptions.fontHeight = 64;
    auto corners = subject::prepareFormula(source, *font, *budget, cornerOptions);
    check(corners.has_value(), "four corner layout");
    auto cornerImage = corners->scene.render(*raster, corners->extent, {0, 0, 0});
    check(cornerImage.has_value(), "four corner raster");
    const auto inkAt = [&](int x, int y) {
      const auto offset = static_cast<std::size_t>(y * corners->extent.width + x) * 3;
      const auto pixels = cornerImage->pixels();

      return pixels[offset] || pixels[offset + 1] || pixels[offset + 2];
    };
    std::vector<std::pair<int, int>> columns;
    bool inBand = false;

    for (int x = 0; x < corners->extent.width; ++x) {
      bool ink = false;

      for (int y = 0; y < corners->extent.height; ++y)
        ink = ink || inkAt(x, y);

      if (ink && !inBand)
        columns.emplace_back(x, x + 1);
      else if (ink)
        columns.back().second = x + 1;

      inBand = ink;
    }

    check(columns.size() == 3, "left indices, base and right indices occupy three separated columns");

    std::vector<std::vector<std::pair<int, int>>> sides;

    for (const auto column : {columns.front(), columns.back()}) {
      std::vector<std::pair<int, int>> rows;
      inBand = false;

      for (int y = 0; y < corners->extent.height; ++y) {
        bool ink = false;

        for (int x = column.first; x < column.second; ++x)
          ink = ink || inkAt(x, y);

        if (ink && !inBand)
          rows.emplace_back(y, y + 1);
        else if (ink)
          rows.back().second = y + 1;

        inBand = ink;
      }

      check(rows.size() == 2, "upper and lower ink are separated on each side");
      check(rows.front().second < corners->baseline && rows.back().second > corners->baseline,
            "each side has ink above and below the base baseline");
      sides.push_back(rows);
    }

    if (sameUpper)
      check(sides[0].front() == sides[1].front(), "identical upper glyphs share pixel rows across both sides");

    if (sameLower)
      check(sides[0].back() == sides[1].back(), "identical lower glyphs share pixel rows across both sides");
  };

  checkCornerRows(R"(\prescript{a}{b}{X}_c^d)", false, false);
  checkCornerRows(R"(\prescript{a}{b}{X}_c^a)", true, false);
  checkCornerRows(R"(\prescript{a}{b}{X}_b^d)", false, true);
  checkCornerRows(R"({{\prescript{a}{b}{X}}}_c^a)", true, false);
  checkCornerRows(R"({{\prescript{a}{b}{X}}}_b^d)", false, true);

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
    render(R"(\prescript{a}{b}{X}_c^d)", options);
    render(R"(\prescript{a}{}{X})", options);
    render(R"(\prescript{}{b}{X})", options);
    render(R"(\prescript{\frac{1}{2}}{n}{X}_i^j)", options);
    render(R"(\int_{-\infty}^{\infty}\frac{1}{1+x^2}\,dx=\pi)", options);
    render(R"(\int_0^1 x\,dx)", options);
    render(R"({\int}_0^1 x\,dx)", options);
    render(R"(\int x\,dx)", options);
    render(R"(\infty)", options);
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

  for (const auto *valid :
       {R"(\sqrt{x})", R"(\sqrt{1+x^2})", R"(\sqrt{\frac{1}{\sqrt{x}}})", R"(\begin{matrix}x\end{matrix})",
        R"(\begin{matrix}a&b\\c&d\end{matrix})", R"(\begin{pmatrix}1&x_2\\\frac{1}{2}&\sqrt{y}\end{pmatrix})",
        R"(\begin{bmatrix}1\\2\\3\end{bmatrix}^2)", R"(\sqrt{\begin{matrix}1&2\end{matrix}})",
        R"(\begin{matrix}\begin{bmatrix}x\end{bmatrix}&y\end{matrix})"}) {
    check(subject::validateFormula(valid, 4096, 128).has_value(), valid);
    render(valid);
  }

  for (const auto *invalid :
       {R"(\sqrt)", R"(\sqrt x)", R"(\sqrt{})", R"(\sqrt{x)", R"(\begin{matrix}\end{matrix})",
        R"(\begin{matrix}&x\end{matrix})", R"(\begin{matrix}x&\end{matrix})", R"(\begin{matrix}x&&y\end{matrix})",
        R"(\begin{matrix}x\\\end{matrix})", R"(\begin{matrix}x&y\\z\end{matrix})", R"(\begin{matrix}x\end{bmatrix})",
        R"(\begin{matrix}x)", R"(\begin matrix)"}) {
    const auto result = subject::validateFormula(invalid, 4096, 128);
    check(!result && result.error() == subject::Error::INVALID_INPUT, "malformed root/matrix rejected");
  }

  for (const auto *unsupported : {R"(\sqrt[3]{x})", R"(\begin{vmatrix}x\end{vmatrix})"}) {
    check(!subject::validateFormula(unsupported, 4096, 128), "unsupported root/matrix remains source");
  }

  check(subject::validateFormula(R"(\sqrt{x})", 4096, 4).has_value(), "root exact node admission");
  const auto rootNodes = subject::validateFormula(R"(\sqrt{x})", 4096, 3);
  check(!rootNodes && rootNodes.error() == subject::Error::LIMIT, "root nodes charged");
  check(subject::validateFormula(R"(\begin{matrix}x\end{matrix})", 4096, 5).has_value(), "matrix exact node admission");
  const auto matrixNodes = subject::validateFormula(R"(\begin{matrix}x\end{matrix})", 4096, 4);
  check(!matrixNodes && matrixNodes.error() == subject::Error::LIMIT, "matrix row and cell nodes charged");
  std::string deepRoots = "x";

  for (int depth = 0; depth < 32; ++depth)
    deepRoots = R"(\sqrt{)" + deepRoots + "}";

  check(subject::validateFormula(deepRoots, 4096, 128).has_value(), "root exact depth admission");
  deepRoots = R"(\sqrt{)" + deepRoots + "}";
  const auto rootDepth = subject::validateFormula(deepRoots, 4096, 128);
  check(!rootDepth && rootDepth.error() == subject::Error::LIMIT, "root nesting bounded");

  const auto rootGeometry = subject::prepareFormula(R"(\sqrt{x})", *font, *budget);
  const auto xGeometry = subject::prepareFormula("x", *font, *budget);
  check(rootGeometry && xGeometry && rootGeometry->extent.width > xGeometry->extent.width &&
          rootGeometry->extent.height > xGeometry->extent.height,
        "root sign and overbar surround visible radicand");
  const auto matrixA = subject::prepareFormula(R"(\begin{matrix}i&WWW\\WW&i\end{matrix})", *font, *budget);
  const auto matrixB = subject::prepareFormula(R"(\begin{matrix}WW&i\\i&WWW\end{matrix})", *font, *budget);
  check(matrixA && matrixB && matrixA->extent == matrixB->extent,
        "matrix column widths are independent of row ordering");
  const auto matrixPlain = subject::prepareFormula(R"(\begin{matrix}1&2\\3&4\end{matrix})", *font, *budget);
  const auto matrixBrackets = subject::prepareFormula(R"(\begin{bmatrix}1&2\\3&4\end{bmatrix})", *font, *budget);
  const auto matrixParentheses = subject::prepareFormula(R"(\begin{pmatrix}1&2\\3&4\end{pmatrix})", *font, *budget);
  check(matrixPlain && matrixBrackets && matrixParentheses && matrixBrackets->extent == matrixParentheses->extent &&
          matrixBrackets->extent.width > matrixPlain->extent.width &&
          matrixBrackets->extent.height > matrixPlain->extent.height,
        "scaled matrix delimiters enclose the entire grid");
  auto matrixWidthLimit = subject::Options{};
  matrixWidthLimit.maxWidth = matrixBrackets->extent.width - 1;
  const auto clippedMatrix =
    subject::prepareFormula(R"(\begin{bmatrix}1&2\\3&4\end{bmatrix})", *font, *budget, matrixWidthLimit);
  check(!clippedMatrix && clippedMatrix.error() == subject::Error::LIMIT,
        "narrow matrix reports fallback instead of clipping cells");

  check(subject::validateFormula("x&y", 4096, 128).has_value(),
        "ampersands outside a matrix retain the existing ASCII atom grammar");
  auto matrixHeightLimit = subject::Options{};
  matrixHeightLimit.maxHeight = matrixBrackets->extent.height - 1;
  const auto tooHighMatrix =
    subject::prepareFormula(R"(\begin{bmatrix}1&2\\3&4\end{bmatrix})", *font, *budget, matrixHeightLimit);
  check(!tooHighMatrix && tooHighMatrix.error() == subject::Error::LIMIT,
        "matrix height bound returns fallback without partial grid");
  const auto beforeRejected = (*budget)->usage().bytes;
  auto rootWidthLimit = subject::Options{};
  rootWidthLimit.maxWidth = 1;
  check(!subject::prepareFormula(R"(\sqrt{\begin{matrix}x&y\end{matrix}})", *font, *budget, rootWidthLimit),
        "rejected nested matrix/root obeys output budget");
  check((*budget)->usage().bytes == beforeRejected, "rejected matrix/root releases transient columns and nodes");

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
  std::string matrixSource = R"(\sqrt{\begin{pmatrix}1&x_2\\\frac{1}{2}&y\end{pmatrix}})";
  auto ownedMatrix = subject::prepareFormula(matrixSource, *font, *budget);
  check(ownedMatrix.has_value(), "owned matrix/root scene");
  matrixSource.clear();
  matrixSource.shrink_to_fit();
  std::string ownedSource = R"(\prescript{a}{b}{X}_c^d)";
  auto ownedCorners = subject::prepareFormula(ownedSource, *font, *budget);
  check(ownedCorners.has_value(), "owned prescript scene");
  ownedSource.clear();
  ownedSource.shrink_to_fit();
  std::string integralSource = R"(\int_{-\infty}^{\infty}\frac{1}{1+x^2}\,dx=\pi)";
  auto ownedIntegral = subject::prepareFormula(integralSource, *font, *budget);
  check(ownedIntegral.has_value(), "owned integral scene");
  integralSource.clear();
  integralSource.shrink_to_fit();
  source.clear();
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  auto image = prepared->scene.render(*raster, prepared->extent, {0, 0, 0});
  check(image.has_value(), "scene retains font and source");
  check(ownedMatrix->scene.render(*raster, ownedMatrix->extent, {0, 0, 0}).has_value(),
        "matrix/root scene retains dynamic source and font after release");
  check(ownedCorners->scene.render(*raster, ownedCorners->extent, {0, 0, 0}).has_value(),
        "prescript scene retains dynamic source and font");
  check(ownedIntegral->scene.render(*raster, ownedIntegral->extent, {0, 0, 0}).has_value(),
        "integral scene retains source and font after release");
  std::stop_source cancelled;
  cancelled.request_stop();
  check(!prepared->scene.render(*raster, prepared->extent, {0, 0, 0}, cancelled.get_token()), "render cancellation");
  std::cout << "component checks passed\n";
}
