// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <reader_chemistry/reader_chemistry.hpp>
#include <string>
#include <utility>
#include <vector>

namespace chemistry = reader_chemistry;

void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

bool samePixels(const portals::RasterImage &left, const portals::RasterImage &right) {
  return left.extent() == right.extent() &&
         std::equal(left.pixels().begin(), left.pixels().end(), right.pixels().begin());
}

bool inkAt(const portals::RasterImage &image, int x, int y, portals::drawing::Color background) {
  const auto at = (static_cast<std::size_t>(y) * image.extent().width + x) * 3;
  const auto pixels = image.pixels();

  return pixels[at] != background.red || pixels[at + 1] != background.green || pixels[at + 2] != background.blue;
}

void unclipped(const portals::RasterImage &image, portals::drawing::Color background) {
  const int width = image.extent().width, height = image.extent().height;
  std::size_t ink = 0;

  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      if (!inkAt(image, x, y, background))
        continue;

      ++ink;
      check(x > 0 && y > 0 && x + 1 < width && y + 1 < height, "visible chemistry ink must not meet raster edges");
    }
  }

  check(ink > 0, "chemical graphic contains actual ink");
}

// Subtract a separately prepared single-bond ring and count connected interior
// ink components. This distinguishes three inner double bonds from one circle
// without knowing the production inset, segment count or stroke placement.
std::size_t extraComponents(const portals::RasterImage &image, const portals::RasterImage &plain,
                            portals::drawing::Color background) {
  check(image.extent() == plain.extent(), "ring variants share a geometric scale");
  const int width = image.extent().width, height = image.extent().height;
  std::vector<unsigned char> extra(static_cast<std::size_t>(width) * height);

  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      extra[static_cast<std::size_t>(y) * width + x] =
        inkAt(image, x, y, background) && !inkAt(plain, x, y, background);
    }
  }

  std::size_t components = 0;
  std::vector<std::size_t> queue;

  for (std::size_t start = 0; start < extra.size(); ++start) {
    if (!extra[start])
      continue;

    ++components;
    extra[start] = 0;
    queue.clear();
    queue.push_back(start);

    for (std::size_t at = 0; at < queue.size(); ++at) {
      const int x = static_cast<int>(queue[at] % width), y = static_cast<int>(queue[at] / width);

      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          const int nextX = x + dx, nextY = y + dy;

          if (nextX < 0 || nextY < 0 || nextX >= width || nextY >= height)
            continue;

          const auto next = static_cast<std::size_t>(nextY) * width + nextX;

          if (extra[next]) {
            extra[next] = 0;
            queue.push_back(next);
          }
        }
      }
    }
  }

  return components;
}

void parserChecks() {
  for (const auto input : {"H2O", "SO4^2-", "SO_{4}^{2-}", "Na^+", "Cl^-", "Og", " H2O\n"})
    check(chemistry::validateChemicalFormula(input, 4096, 128).has_value(), "valid bounded chemical formula");

  for (const auto input : {"", "H0O", "H02O", "SO4^0-", "SO4^2", "SO4^{2-", "SO4^2- junk", "H_{}", "H^--", "\\input{x}",
                           "Xx", "Ca(OH)2", "H2 + O2", "H2O;", "H2O\xFF"})
    check(!chemistry::validateChemicalFormula(input, 4096, 128), "unsupported or malformed formula stays source");

  check(!chemistry::validateChemicalFormula("H2O", 2, 128), "original input byte bound");
  check(chemistry::validateChemicalFormula("H2O", 3, 2).has_value(), "byte bound does not count inserted delimiters");
  check(!chemistry::validateChemicalFormula("SO4^2-", 16, 2), "charge consumes one chemistry item");
  check(!chemistry::validateChemicalFormula("H", 4097, 128), "absolute byte bound");
  check(!chemistry::validateChemicalFormula("H", 4096, 129), "absolute item bound");

  auto explicitBonds = chemistry::parseStructure("*6(-=-=-=)", 32, 6);
  auto aromatic = chemistry::parseStructure("**6(------)", 32, 6);

  check(explicitBonds.has_value() && aromatic.has_value(), "both ring forms parse into owned graphs");
  check(!explicitBonds->aromatic && aromatic->aromatic, "aromaticity is explicit graph data");
  check(std::count(explicitBonds->bonds.begin(), explicitBonds->bonds.end(), chemistry::BondOrder::DOUBLE) == 3,
        "Kekule ring contains three double bonds");
  check(std::all_of(aromatic->bonds.begin(), aromatic->bonds.end(),
                    [](auto order) {
                      return order == chemistry::BondOrder::SINGLE;
                    }),
        "aromatic circle does not duplicate explicit double edges");
  check(chemistry::validateStructure(" * 6 ( - = - = - = ) \n", 64, 6).has_value(), "ring token whitespace");

  for (const auto input : {"*5(-----)", "*6(-=-=-)", "*6(-=-=-=-)", "*6(-=-=-=", "**6(-=-=-=)", "*6(-=-X-=)",
                           "*6(-=-=-=)extra", "*6(-=(-OH)-=-=)", "*6(---#--)", "\\chemfig{*6(------)}"})
    check(!chemistry::validateStructure(input, 128, 128), "unsupported structural notation rejected");

  check(!chemistry::validateStructure("*6(-=-=-=)", 32, 5), "ring requires six vertex items");
}

void matrix(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  const auto initial = budget->usage().bytes;
  std::size_t combinations = 0;

  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                             portals::drawing::Font::builtinMono}) {
    auto font = factory(budget);
    check(font.has_value(), "chemical matrix face");

    for (const bool dark : {false, true}) {
      for (const double size : {12.0, 24.0, 48.0}) {
        chemistry::Options options;
        options.fontHeight = size;
        options.foreground = dark ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};
        options.fill = dark ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};

        for (const int width : {160, 300}) {
          options.maxWidth = width;

          for (const auto &pair : {std::pair{"H2O", "H_{2}O"}, std::pair{"SO4^2-", "SO_{4}^{2-}"}}) {
            auto prepared = chemistry::prepareChemicalFormula(pair.first, *font, budget, options);
            auto oracle = reader_math::prepareFormula(pair.second, *font, budget, options);
            check(prepared.has_value() && oracle.has_value(), "chemical formula fits narrow bounds");
            check(prepared->baseline == oracle->baseline, "chemical baseline matches explicit index composition");
            auto image = prepared->scene.render(raster, prepared->extent, options.fill);
            auto expected = oracle->scene.render(raster, oracle->extent, options.fill);
            check(image.has_value() && expected.has_value() && samePixels(*image, *expected),
                  "chemistry retains independently authored main/subscript/charge pixels");
            unclipped(*image, options.fill);
          }

          auto plain = chemistry::prepareStructure("*6(------)", *font, budget, options);
          auto doubleBonds = chemistry::prepareStructure("*6(-=-=-=)", *font, budget, options);
          auto aromatic = chemistry::prepareStructure("**6(------)", *font, budget, options);

          if (!plain) {
            check(plain.error() == chemistry::Error::LIMIT && !doubleBonds && !aromatic,
                  "insufficient width rejects all equal-scale ring variants");
          } else {
            check(doubleBonds.has_value() && aromatic.has_value(), "ring presentations fit without topology changes");
            auto plainImage = plain->scene.render(raster, plain->extent, options.fill);
            auto doubleImage = doubleBonds->scene.render(raster, doubleBonds->extent, options.fill);
            auto aromaticImage = aromatic->scene.render(raster, aromatic->extent, options.fill);
            check(plainImage.has_value() && doubleImage.has_value() && aromaticImage.has_value(), "ring rasters");
            check(extraComponents(*doubleImage, *plainImage, options.fill) == 3,
                  "three separate inset double-bond strokes");
            check(extraComponents(*aromaticImage, *plainImage, options.fill) == 1,
                  "one closed aromatic-circle component");
            const int midX = aromaticImage->extent().width / 2, midY = aromaticImage->extent().height / 2;
            check(!inkAt(*aromaticImage, midX, midY, options.fill), "aromatic center remains unfilled");
            unclipped(*doubleImage, options.fill);
            unclipped(*aromaticImage, options.fill);
          }

          ++combinations;
        }
      }
    }
  }

  check(budget->usage().bytes == initial, "matrix releases all scene, scratch, font and raster credits");
  std::cout << "chemical matrix: " << combinations << " face/palette/size/width combinations\n";
}

int main() {
  parserChecks();
  auto root = portals::SourceBudget::create();
  check(root.has_value(), "budget");
  auto font = portals::drawing::Font::builtinSerif(*root);
  check(font.has_value(), "font");
  portals::RasterOptions rasterOptions;
  rasterOptions.budget = *root;
  auto raster = portals::RasterContext::create(rasterOptions);
  check(raster.has_value(), "raster");
  matrix(*root, *raster);
  chemistry::Options tight;
  tight.maxInputBytes = 3;
  tight.maxItems = 2;
  check(chemistry::prepareChemicalFormula("H2O", *font, *root, tight).has_value(),
        "exact source byte and chemistry item limits survive internal expansion");
  std::stop_source cancelled;
  cancelled.request_stop();
  auto stopped = chemistry::prepareChemicalFormula("H2O", *font, *root, {}, cancelled.get_token());
  auto ringStopped = chemistry::prepareStructure("*6(-=-=-=)", *font, *root, {}, cancelled.get_token());
  check(!stopped && stopped.error() == chemistry::Error::CANCELLED && !ringStopped &&
          ringStopped.error() == chemistry::Error::CANCELLED,
        "pre-cancel errors preserved");

  for (const double invalid :
       {0.0, -1.0, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
    chemistry::Options options;
    options.fontHeight = invalid;
    check(!chemistry::prepareChemicalFormula("H2O", *font, *root, options) &&
            !chemistry::prepareStructure("*6(-=-=-=)", *font, *root, options),
          "nonfinite or invalid font options rejected");
  }

  chemistry::Options tooSmall;
  tooSmall.maxWidth = 1;
  check(!chemistry::prepareChemicalFormula("H2O", *font, *root, tooSmall) &&
          !chemistry::prepareStructure("*6(-=-=-=)", *font, *root, tooSmall),
        "width never clips output");
  portals::SourceBudgetOptions smallOptions;
  smallOptions.maxBytes = portals::SourceBudget::ROOT_METADATA_BYTES + 1;
  auto small = portals::SourceBudget::create(smallOptions);
  check(small.has_value(), "limited budget");
  auto deniedFormula = chemistry::prepareChemicalFormula("H2O", *font, *small);
  auto deniedRing = chemistry::prepareStructure("*6(-=-=-=)", *font, *small);
  check(!deniedFormula && deniedFormula.error() == chemistry::Error::WOULD_BLOCK && !deniedRing &&
          deniedRing.error() == chemistry::Error::WOULD_BLOCK,
        "admission remains retryable");
  std::string source = "SO4^2-";
  auto retained = chemistry::prepareChemicalFormula(source, *font, *root);
  check(retained.has_value(), "retained scene");
  source.assign(512, 'x');
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  auto image = retained->scene.render(*raster, retained->extent, {0, 0, 0});
  check(image.has_value(), "scene owns translated text and font after caller destruction");
  auto cancelledImage = retained->scene.render(*raster, retained->extent, {0, 0, 0}, cancelled.get_token());
  check(!cancelledImage && cancelledImage.error() == portals::drawing::Error::CANCELLED,
        "render cancellation preserved");
  std::cout << "chemistry component checks passed\n";
}
