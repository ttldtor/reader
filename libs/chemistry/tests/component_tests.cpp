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

struct InkComponent {
  std::vector<std::pair<int, int>> points;
  int left{}, top{}, right{}, bottom{};
};

std::vector<InkComponent> components(const portals::RasterImage &image, portals::drawing::Color background) {
  const int width = image.extent().width, height = image.extent().height;
  std::vector<unsigned char> remaining(static_cast<std::size_t>(width) * height);
  std::vector<InkComponent> result;

  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      remaining[static_cast<std::size_t>(y) * width + x] = inkAt(image, x, y, background);

  for (std::size_t start = 0; start < remaining.size(); ++start) {
    if (!remaining[start])
      continue;

    InkComponent component;

    component.left = component.right = static_cast<int>(start % width);
    component.top = component.bottom = static_cast<int>(start / width);
    component.points.emplace_back(component.left, component.top);
    remaining[start] = 0;

    for (std::size_t at = 0; at < component.points.size(); ++at) {
      const auto [x, y] = component.points[at];

      component.left = std::min(component.left, x);
      component.right = std::max(component.right, x);
      component.top = std::min(component.top, y);
      component.bottom = std::max(component.bottom, y);

      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          const int xx = x + dx, yy = y + dy;

          if (xx < 0 || yy < 0 || xx >= width || yy >= height)
            continue;

          const auto next = static_cast<std::size_t>(yy) * width + xx;

          if (remaining[next]) {
            remaining[next] = 0;
            component.points.emplace_back(xx, yy);
          }
        }
      }
    }

    result.push_back(std::move(component));
  }

  return result;
}

bool hasHole(const InkComponent &component) {
  const int width = component.right - component.left + 3, height = component.bottom - component.top + 3;
  std::vector<unsigned char> cells(static_cast<std::size_t>(width) * height);

  for (const auto [x, y] : component.points)
    cells[static_cast<std::size_t>(y - component.top + 1) * width + x - component.left + 1] = 1;

  std::vector<std::pair<int, int>> queue{{0, 0}};

  cells[0] = 2;

  for (std::size_t at = 0; at < queue.size(); ++at) {
    const auto [x, y] = queue[at];

    for (const auto [dx, dy] : {std::pair{0, 1}, std::pair{1, 0}, std::pair{0, -1}, std::pair{-1, 0}}) {
      const int xx = x + dx, yy = y + dy;

      if (xx < 0 || yy < 0 || xx >= width || yy >= height)
        continue;

      const auto next = static_cast<std::size_t>(yy) * width + xx;

      if (cells[next] == 0) {
        cells[next] = 2;
        queue.emplace_back(xx, yy);
      }
    }
  }

  return std::find(cells.begin(), cells.end(), 0) != cells.end();
}

int distanceSquared(const InkComponent &first, const InkComponent &second) {
  int nearest = std::numeric_limits<int>::max();

  for (const auto [x, y] : first.points)
    for (const auto [xx, yy] : second.points)
      nearest = std::min(nearest, (x - xx) * (x - xx) + (y - yy) * (y - yy));

  return nearest;
}

// Find the unchanged bare-ring ink under an integer translation. This oracle
// does not use layout radii, branch lengths, label origins or production gaps.
std::pair<int, int> findRing(const portals::RasterImage &bare, const portals::RasterImage &phenol,
                             portals::drawing::Color background) {
  std::vector<std::pair<int, int>> ink;

  for (int y = 0; y < bare.extent().height; ++y)
    for (int x = 0; x < bare.extent().width; ++x)
      if (inkAt(bare, x, y, background))
        ink.emplace_back(x, y);

  std::pair<int, int> answer;
  std::size_t found = 0;

  for (int dy = 0; dy <= phenol.extent().height - bare.extent().height; ++dy) {
    for (int dx = 0; dx <= phenol.extent().width - bare.extent().width; ++dx) {
      if (std::all_of(ink.begin(), ink.end(), [&](const auto &point) {
            return inkAt(phenol, point.first + dx, point.second + dy, background);
          })) {
        answer = {dx, dy};
        ++found;
      }
    }
  }

  check(found == 1, "phenol preserves exactly one unchanged bare-ring ink mask");

  return answer;
}

std::string phenolSource(std::size_t vertex, bool aromatic, bool initial = false) {
  std::string source = aromatic ? "**6(" : "*6(";

  if (initial)
    source += "(-OH)";

  for (std::size_t edge = 0; edge < 6; ++edge) {
    source += aromatic || edge % 2 == 0 ? '-' : '=';

    if (!initial && (edge + 1) % 6 == vertex)
      source += "(-OH)";
  }

  return source + ')';
}

void phenolParserChecks() {
  for (const bool aromatic : {false, true}) {
    for (std::size_t vertex = 0; vertex < 6; ++vertex) {
      auto parsed = chemistry::parseStructure(phenolSource(vertex, aromatic), 128, 7);

      check(parsed.has_value() && parsed->hydroxyVertex == vertex && parsed->aromatic == aromatic,
            "branch belongs to the destination vertex, including the closing edge");
    }

    auto initial = chemistry::parseStructure(phenolSource(0, aromatic, true), 128, 7);
    auto closing = chemistry::parseStructure(phenolSource(0, aromatic), 128, 7);

    check(initial.has_value() && closing.has_value() && initial->hydroxyVertex == closing->hydroxyVertex &&
            initial->bonds == closing->bonds,
          "initial and closing-edge syntax identify the same atom");
  }

  auto limited = chemistry::parseStructure("*6(-(-OH)=-=-=)", 128, 6);

  check(!limited && limited.error() == chemistry::Error::LIMIT, "OH consumes an attached-group item");

  for (const auto source : {"*6((-OH)-=-=-=(-OH))", "*6(-(-Cl)=-=-=)", "*6(-(-O(-H))=-=-=)", "*6(-(-[:30]OH)=-=-=)",
                            "*6(-(-HO)=-=-=)", "*6(-(-OH=-=-=)", "*6(-(-OH))=-=-=)", "*6(-(-OH)=-=-=)tail"})
    check(!chemistry::validateStructure(source, 128, 128), "unsupported branch grammar remains rejected");
}

std::string polyhydroxySource(unsigned mask, bool aromatic) {
  std::string source = aromatic ? "**6(" : "*6(";

  for (std::size_t edge = 0; edge < 6; ++edge) {
    source += aromatic || edge % 2 == 0 ? '-' : '=';

    if (mask & (1u << ((edge + 1) % 6)))
      source += "(-OH)";
  }

  return source + ')';
}

void polyhydroxyChecks(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  const auto initial = budget->usage().bytes;

  {
    auto font = portals::drawing::Font::builtinSans(budget);

    check(font.has_value(), "polyhydroxy face");

    for (const bool aromatic : {false, true}) {
      for (unsigned mask = 1; mask < (1u << 6); ++mask) {
        const auto source = polyhydroxySource(mask, aromatic);
        unsigned count = 0;

        for (std::size_t i = 0; i < 6; ++i)
          count += (mask >> i) & 1u;

        auto ring = chemistry::parseStructure(source, 128, 6 + count);

        check(ring.has_value() && ring->aromatic == aromatic, "all vertex combinations parse within exact item budget");

        for (std::size_t i = 0; i < 6; ++i)
          check(ring->hydroxyVertices[i] == ((mask & (1u << i)) != 0), "each OH attaches to its destination vertex");

        auto limited = chemistry::parseStructure(source, 128, 5 + count);

        check(!limited && limited.error() == chemistry::Error::LIMIT, "each OH consumes one item");

        chemistry::Options options;

        options.fontHeight = 24;
        options.maxWidth = 600;
        options.maxHeight = 600;
        options.foreground = mask % 2 ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};
        options.fill = mask % 2 ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};
        auto scene = chemistry::prepareStructure(source, *font, budget, options);
        auto bare = chemistry::prepareStructure(aromatic ? "**6(------)" : "*6(-=-=-=)", *font, budget, options);

        check(scene.has_value() && bare.has_value(), "all combinations fit normal viewport without label collision");

        auto image = scene->scene.render(raster, scene->extent, options.fill);
        auto bareImage = bare->scene.render(raster, bare->extent, options.fill);

        check(image.has_value() && bareImage.has_value(), "polyhydroxy and bare-ring rasters render");
        unclipped(*image, options.fill);
        check(components(*image, options.fill).size() == components(*bareImage, options.fill).size() + count * 2,
              "all O and H glyphs remain distinct from each other and the bonded ring");
      }
    }
  }

  check(budget->usage().bytes == initial, "polyhydroxy scenes and raster leases are released");
}

void compactHydroxyMatrix(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  const auto initial = budget->usage().bytes;

  {
    auto font = portals::drawing::Font::builtinSans(budget);

    check(font.has_value(), "compact hydroxy face");

    for (const bool aromatic : {false, true}) {
      for (unsigned mask = 1; mask < (1u << 6); ++mask) {
        const auto source = polyhydroxySource(mask, aromatic);
        const auto parsed = chemistry::parseStructure(source, 128, 12);

        check(parsed.has_value(), "compact structure parses");

        const auto count = std::count(parsed->hydroxyVertices.begin(), parsed->hydroxyVertices.end(), true);
        chemistry::Options options;

        options.fontHeight = 30;
        options.maxWidth = 260;
        options.maxHeight = 600;
        options.foreground = mask % 2 ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};
        options.fill = mask % 2 ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};

        auto compact = chemistry::prepareStructure(source, *font, budget, options);
        auto bare = chemistry::prepareStructure(aromatic ? "**6(------)" : "*6(-=-=-=)", *font, budget, options);

        check(compact.has_value() && bare.has_value(), "every OH combination fits a 260px reading column");

        auto image = compact->scene.render(raster, compact->extent, options.fill);
        auto bareImage = bare->scene.render(raster, bare->extent, options.fill);

        check(image.has_value() && bareImage.has_value(), "compact hydroxy raster");
        unclipped(*image, options.fill);
        check(components(*image, options.fill).size() == components(*bareImage, options.fill).size() + count * 2,
              "compact labels and branch bonds remain isolated");
        check(compact->extent.width <= 260, "compact scene fits the requested width");

        if (mask == 3 || mask == 63)
          findRing(*bareImage, *image, options.fill);

        if (mask == 63) {
          options.maxWidth = 600;
          auto wide = chemistry::prepareStructure(source, *font, budget, options);

          check(wide.has_value(), "wide full-length layout prepares");

          options.maxWidth = 1000;
          auto wider = chemistry::prepareStructure(source, *font, budget, options);

          check(wider.has_value(), "unconstrained full-length layout prepares");

          auto wideImage = wide->scene.render(raster, wide->extent, options.fill);
          auto widerImage = wider->scene.render(raster, wider->extent, options.fill);

          check(wideImage.has_value() && widerImage.has_value() && samePixels(*wideImage, *widerImage),
                "ample width preserves identical full-length raster");

          const auto glyphSizes = [&](const portals::RasterImage &rasterImage) {
            std::vector<std::pair<int, int>> sizes;

            for (const auto &part : components(rasterImage, options.fill)) {
              const int width = part.right - part.left + 1, height = part.bottom - part.top + 1;

              if (width <= options.fontHeight && height <= options.fontHeight)
                sizes.emplace_back(width, height);
            }

            std::sort(sizes.begin(), sizes.end());

            return sizes;
          };

          const auto wideGlyphs = glyphSizes(*wideImage);
          const auto compactGlyphs = glyphSizes(*image);

          check(wideGlyphs.size() == 12 && compactGlyphs.size() == 12, "six separate O and H glyphs in both layouts");

          for (std::size_t glyph = 0; glyph < wideGlyphs.size(); ++glyph)
            check(std::abs(wideGlyphs[glyph].first - compactGlyphs[glyph].first) <= 1 &&
                    std::abs(wideGlyphs[glyph].second - compactGlyphs[glyph].second) <= 1,
                  "compact labels retain measured font size within raster phase");

          check(wide->extent.width > compact->extent.width, "dense compact layout actually shortens branch geometry");

          options.maxWidth = 20;
          auto impossible = chemistry::prepareStructure(source, *font, budget, options);

          check(!impossible && impossible.error() == chemistry::Error::LIMIT,
                "impossible width fails with LIMIT rather than scaling or clipping");
        }
      }
    }
  }

  check(budget->usage().bytes == initial, "compact scene, glyph and raster credits released");
}

void compactHydroxyFaces(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  const auto initial = budget->usage().bytes;

  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                             portals::drawing::Font::builtinMono}) {
    auto font = factory(budget);

    check(font.has_value(), "compact cross-face font");

    for (const bool aromatic : {false, true}) {
      for (const unsigned mask : {3u, 21u, 63u}) {
        chemistry::Options options;

        options.fontHeight = 30;
        options.maxWidth = 260;
        options.maxHeight = 600;

        auto scene = chemistry::prepareStructure(polyhydroxySource(mask, aromatic), *font, budget, options);
        auto bare = chemistry::prepareStructure(aromatic ? "**6(------)" : "*6(-=-=-=)", *font, budget, options);

        check(scene.has_value() && bare.has_value(), "representative OH combinations fit across bundled fonts");

        auto image = scene->scene.render(raster, scene->extent, options.fill);
        auto bareImage = bare->scene.render(raster, bare->extent, options.fill);

        check(image.has_value() && bareImage.has_value(), "cross-face compact scenes render");
        unclipped(*image, options.fill);

        const std::size_t count = mask == 3 ? 2 : mask == 21 ? 3 : 6;

        check(components(*image, options.fill).size() == components(*bareImage, options.fill).size() + count * 2,
              "cross-face compact labels are isolated");
      }
    }
  }

  check(budget->usage().bytes == initial, "cross-face compact scenes release credits");
}

void denseHydroxyMatrix(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  const auto initial = budget->usage().bytes;
  std::size_t fitted = 0, rejected = 0;

  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                             portals::drawing::Font::builtinMono}) {
    auto font = factory(budget);

    check(font.has_value(), "dense hydroxy face");

    for (const bool dark : {false, true}) {
      for (const double size : {18.0, 36.0}) {
        chemistry::Options options;

        options.fontHeight = size;
        options.foreground = dark ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};
        options.fill = dark ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};

        for (const int width : {160, 300}) {
          options.maxWidth = width;

          for (const bool aromatic : {false, true}) {
            for (const unsigned mask : {3u, 63u}) {
              auto scene = chemistry::prepareStructure(polyhydroxySource(mask, aromatic), *font, budget, options);

              if (!scene) {
                check(scene.error() == chemistry::Error::LIMIT, "dense labels reject limits explicitly");
                ++rejected;
                continue;
              }

              auto image = scene->scene.render(raster, scene->extent, options.fill);
              auto bare = chemistry::prepareStructure(aromatic ? "**6(------)" : "*6(-=-=-=)", *font, budget, options);

              check(image.has_value() && bare.has_value(), "dense labels and bare ring prepare");

              auto bareImage = bare->scene.render(raster, bare->extent, options.fill);

              check(bareImage.has_value(), "dense label bare-ring raster");
              unclipped(*image, options.fill);
              const std::size_t count = mask == 3u ? 2 : 6;

              check(components(*image, options.fill).size() == components(*bareImage, options.fill).size() + count * 2,
                    "dense O and H glyphs remain isolated from neighbouring groups and bonds");
              ++fitted;
            }
          }
        }
      }
    }
  }

  check(fitted > 0 && rejected > 0, "dense label matrix covers both fitting and explicit limit rejection");
  check(budget->usage().bytes == initial, "dense label scenes and font leases are released");
  std::cout << "dense hydroxy matrix: " << fitted << " rendered, " << rejected << " limit cases\n";
}

void phenolMatrix(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  const auto initial = budget->usage().bytes;
  std::size_t fitted = 0, rejected = 0;

  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                             portals::drawing::Font::builtinMono}) {
    auto font = factory(budget);

    check(font.has_value(), "phenol face");

    for (const bool dark : {false, true}) {
      for (const double size : {12.0, 24.0, 48.0}) {
        chemistry::Options options;

        options.fontHeight = size;
        options.foreground = dark ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};
        options.fill = dark ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};

        for (const int width : {160, 300}) {
          options.maxWidth = width;

          for (const bool aromatic : {false, true}) {
            for (std::size_t vertex = 0; vertex < 6; ++vertex) {
              auto scene = chemistry::prepareStructure(phenolSource(vertex, aromatic), *font, budget, options);

              if (!scene) {
                check(scene.error() == chemistry::Error::LIMIT, "narrow phenol fails explicitly without clipping");
                ++rejected;
                continue;
              }

              auto image = scene->scene.render(raster, scene->extent, options.fill);
              auto bare = chemistry::prepareStructure(aromatic ? "**6(------)" : "*6(-=-=-=)", *font, budget, options);

              check(image.has_value() && bare.has_value(), "phenol and its equal-scale bare ring render");

              auto ringImage = bare->scene.render(raster, bare->extent, options.fill);

              check(ringImage.has_value(), "bare-ring oracle pixels");
              unclipped(*image, options.fill);

              const auto [dx, dy] = findRing(*ringImage, *image, options.fill);
              auto parts = components(*image, options.fill);
              auto bareParts = components(*ringImage, options.fill);

              check(parts.size() == bareParts.size() + 2, "O and H stay separate from each other and the bonded ring");

              std::vector<const InkComponent *> letters;
              const InkComponent *bondedRing = nullptr;

              for (const auto &part : parts) {
                if (part.left > dx + ringImage->extent().width || part.right < dx ||
                    part.top > dy + ringImage->extent().height || part.bottom < dy) {
                  letters.push_back(&part);
                } else if (!bondedRing || part.points.size() > bondedRing->points.size()) {
                  bondedRing = &part;
                }
              }

              check(letters.size() == 2 && bondedRing, "both label glyphs lie outside the original ring extent");

              const InkComponent *oxygen = hasHole(*letters[0]) ? letters[0] : letters[1];
              const InkComponent *hydrogen = oxygen == letters[0] ? letters[1] : letters[0];

              check(hasHole(*oxygen) && !hasHole(*hydrogen), "the label contains distinct O and H ink shapes");
              check(distanceSquared(*bondedRing, *oxygen) > 2, "bond ends outside oxygen ink with a visible gap");
              check(distanceSquared(*bondedRing, *oxygen) < distanceSquared(*bondedRing, *hydrogen),
                    "the bond approaches oxygen rather than hydrogen in every direction");
              ++fitted;
            }
          }
        }
      }
    }
  }

  check(fitted > 0 && rejected > 0, "phenol matrix exercises fitting and explicit narrow rejection");
  check(budget->usage().bytes == initial, "phenol matrix releases glyph, scene, font and raster credits");
  std::cout << "phenol matrix: " << fitted << " rendered, " << rejected << " width-limit cases\n";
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
                           "*6(-=-=-=)extra", "*6(-=(-Cl)-=-=)", "*6(---#--)", "\\chemfig{*6(------)}"})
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
  phenolParserChecks();
  auto root = portals::SourceBudget::create();
  check(root.has_value(), "budget");
  auto font = portals::drawing::Font::builtinSerif(*root);
  check(font.has_value(), "font");
  portals::RasterOptions rasterOptions;
  rasterOptions.budget = *root;
  auto raster = portals::RasterContext::create(rasterOptions);
  check(raster.has_value(), "raster");
  matrix(*root, *raster);
  phenolMatrix(*root, *raster);
  polyhydroxyChecks(*root, *raster);
  compactHydroxyMatrix(*root, *raster);
  compactHydroxyFaces(*root, *raster);
  denseHydroxyMatrix(*root, *raster);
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
  auto phenolStopped = chemistry::prepareStructure("*6(-(-OH)=-=-=)", *font, *root, {}, cancelled.get_token());
  check(!phenolStopped && phenolStopped.error() == chemistry::Error::CANCELLED, "phenol pre-cancellation");
  auto deniedPhenol = chemistry::prepareStructure("*6(-(-OH)=-=-=)", *font, *small);
  check(!deniedPhenol && deniedPhenol.error() == chemistry::Error::WOULD_BLOCK, "phenol admission is retryable");
  std::string phenolInput = "*6(-(-OH)=-=-=)";
  auto phenolRetained = chemistry::prepareStructure(phenolInput, *font, *root);
  check(phenolRetained.has_value(), "retained phenol");
  phenolInput.assign(512, 'x');
  std::string source = "SO4^2-";
  auto retained = chemistry::prepareChemicalFormula(source, *font, *root);
  check(retained.has_value(), "retained scene");
  source.assign(512, 'x');
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  auto image = retained->scene.render(*raster, retained->extent, {0, 0, 0});
  check(image.has_value(), "scene owns translated text and font after caller destruction");
  auto phenolImage = phenolRetained->scene.render(*raster, phenolRetained->extent, {0, 0, 0});
  check(phenolImage.has_value(), "phenol scene owns glyph labels and font after caller destruction");
  auto cancelledImage = retained->scene.render(*raster, retained->extent, {0, 0, 0}, cancelled.get_token());
  check(!cancelledImage && cancelledImage.error() == portals::drawing::Error::CANCELLED,
        "render cancellation preserved");
  std::cout << "chemistry component checks passed\n";
}
