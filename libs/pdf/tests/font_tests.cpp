// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/cff.hpp"
#include "../src/cff_names.hpp"
#include "../src/content.hpp"
#include "../src/win_ansi.hpp"
#include "test_cff_fixture.hpp"
#include "test_font_fixture.hpp"

#include <algorithm>
#include <iostream>
#include <iterator>

using namespace reader_pdf;
using namespace reader_pdf::detail;

namespace {
using Data = std::vector<std::uint8_t>;

void require(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

std::uint32_t get32(const Data &bytes, std::size_t offset) {
  return (std::uint32_t(bytes.at(offset)) << 24) | (std::uint32_t(bytes.at(offset + 1)) << 16) |
         (std::uint32_t(bytes.at(offset + 2)) << 8) | bytes.at(offset + 3);
}

std::size_t tableOffset(const Data &bytes, std::uint32_t tag) {
  const auto count = unsigned(bytes.at(4)) * 256 + bytes.at(5);

  for (unsigned index = 0; index < count; ++index) {
    const auto offset = 12 + std::size_t(index) * 16;

    if (get32(bytes, offset) == tag) {
      return get32(bytes, offset + 8);
    }
  }

  throw std::runtime_error("Missing test fixture table");
}

template <class F> void error(F action, ErrorCode code) {
  try {
    action();
  } catch (const Error &failure) {
    require(failure.code() == code, "Wrong font error category");
    return;
  }

  throw std::runtime_error("Expected font error was not thrown");
}

void checkOutline(const Glyph &glyph) {
  require(glyph.advance > 0 && std::isfinite(glyph.advance), "Invalid advance");
  require(!glyph.contours.empty(), "Missing contours");

  for (const auto &contour : glyph.contours) {
    require(contour.size() >= 3, "Short contour");
    require(contour.front().x == contour.back().x && contour.front().y == contour.back().y, "Unclosed contour");

    for (auto point : contour) {
      require(std::isfinite(point.x) && std::isfinite(point.y), "Non-finite outline");
    }
  }
}

void standardRasterContracts(const Font &font, bool italic, const Charge &charge) {
  if (!italic) {
    const auto n = font('n', charge);
    double left = n.advance, right = 0;
    for (const auto &contour : n.contours) {
      for (auto point : contour) {
        left = std::min(left, point.x);
        right = std::max(right, point.x);
      }
    }

    // Two adjacent stems need at least one pixel of clearance at 24 px/em,
    // including the terminals on the bold serif face.
    require((n.advance + left - right) * 24 >= 1, "Adjacent n stems touch");

    for (char code : std::string_view{"ft"}) {
      const auto glyph = font(code, charge);
      const auto &bar = glyph.contours.back();
      const auto [first, last] = std::minmax_element(bar.begin(), bar.end(), [](Point a, Point b) {
        return a.x < b.x;
      });
      require(last->x - first->x >= .65 * glyph.advance, "Narrow glyph lost its crossbar");
    }
  }

  for (char code : std::string_view{"O8"}) {
    const auto glyph = font(code, charge);
    Image image{128, 128, std::vector<std::uint8_t>(128 * 128 * 3, 255)};
    Shape shape;
    shape.contours = glyph.contours;
    shape.clip = {0, 0, 1, 1};
    paintShape(image, shape, Matrix{128, 0, 0, 128, 0, 0}, charge);

    // Counter centers must stay white. A filled blob can have the correct
    // advance and closed contours while making O/8 unreadable.
    for (double y : (code == '8' ? std::vector<double>{.175, .535} : std::vector<double>{.350})) {
      const auto x = static_cast<std::size_t>((glyph.advance * .5 + (italic ? y * .2 : 0)) * 128);
      const auto row = static_cast<std::size_t>(y * 128);
      require(image.pixels.at((row * image.width + x) * 3) == 255, "Standard glyph counter is filled");
    }

    require(std::count(image.pixels.begin(), image.pixels.end(), 0) > 300, "Standard glyph disappeared");
  }
}

void cffFonts(const Charge &charge) {
  using namespace reader_pdf::test;
  const auto fontFor = [&](CffData data, bool identity = false) {
    FontSpec spec;
    spec.cff = std::move(data);
    spec.identity = identity;

    return makeFont(std::move(spec), charge);
  };
  const auto font = fontFor(makeCff());
  const auto a = font('A', charge), b = font('B', charge);
  checkOutline(a);
  checkOutline(b);
  require(std::abs(a.advance - .6) < 1e-10, "CFF default width changed");
  require(a.contours.front().size() == 5 && b.contours.front().size() > 10, "CFF cubic not flattened");
  require(std::abs(a.contours[0][0].x - .01) < 1e-10, "CFF FontMatrix changed");
  double top{};
  for (auto point : b.contours.front()) {
    top = std::max(top, point.y);
  }
  require(std::abs(top - .3) < .001, "CFF cubic height changed");

  const auto cid = fontFor(makeCff(true), true);
  require(cid(500, charge).contours.size() == 1, "CID did not select its charset glyph");
  error(
    [&] {
      cid(1, charge);
    },
    ErrorCode::UNSUPPORTED);

  auto program = type2({650, 0, 10}, 1);
  program.insert(program.end(), {19, 0x80});
  cffAppend(program, type2({10, 0}, 21));
  cffAppend(program, type2({-107}, 10));
  program.push_back(14);
  auto subr = type2({200, 0, 0, 700, -200, 0}, 5);
  subr.push_back(11);
  const auto local = fontFor(makeCff(false, {{14}, program}, {subr}));
  require(local('A', charge).contours[0].size() == 5 && std::abs(local('A', charge).advance - .650) < 1e-10,
          "CFF width, hint mask or local subroutine changed");

  auto globalProgram = type2({8, 2}, 1210);
  cffAppend(globalProgram, type2({0}, 21));
  cffAppend(globalProgram, type2({-107}, 29));
  globalProgram.push_back(14);
  const auto global = fontFor(makeCff(false, {{14}, globalProgram}, {}, {subr}));
  require(global('A', charge).contours[0][0].x == a.contours[0][0].x, "Type2 arithmetic/global call changed");

  for (auto op : {1234u, 1235u, 1236u, 1237u}) {
    auto p = type2({0, 0}, 21);
    auto values = op == 1234   ? std::vector<int>{10, 20, 15, 20, 20, 20, 10}
                  : op == 1235 ? std::vector<int>{10, 0, 20, 15, 20, 0, 20, 0, 20, -15, 10, 0, 50}
                  : op == 1236 ? std::vector<int>{10, 0, 20, 15, 20, 20, 20, -15, 10}
                               : std::vector<int>{10, 0, 20, 15, 20, 0, 20, 0, 20, -15, 10};
    cffAppend(p, type2(values, op));
    p.push_back(14);
    checkOutline(fontFor(makeCff(false, {{14}, p}))('A', charge));
  }

  auto recursive = type2({-107}, 10);
  recursive.push_back(11);
  const auto recursion = fontFor(makeCff(false, {{14}, program}, {recursive}));
  error(
    [&] {
      recursion('A', charge);
    },
    ErrorCode::LIMIT);

  auto malformed = makeCff();
  malformed.resize(12);
  error(
    [&] {
      fontFor(malformed);
    },
    ErrorCode::INVALID);
  const auto emptyStack = fontFor(makeCff(false, {{14}, {5, 14}}));
  error(
    [&] {
      emptyStack('A', charge);
    },
    ErrorCode::INVALID);
  auto noReturn = type2({10, 0}, 21);
  const auto incomplete = fontFor(makeCff(false, {{14}, noReturn}));
  error(
    [&] {
      incomplete('A', charge);
    },
    ErrorCode::INVALID);

  unsigned calls{};
  bool thrown{};
  try {
    font('B', [&](std::size_t, std::size_t) {
      if (++calls == 5)
        throw std::logic_error("CFF budget callback");
    });
  } catch (const std::logic_error &) {
    thrown = true;
  }
  require(thrown, "CFF lost callback exception");
  require(font('B', charge).contours[0].size() == b.contours[0].size(), "Failed CFF call mutated the font");

  Font retained;
  {
    auto source = makeCff();
    FontSpec spec;
    spec.cff = source;
    spec.glyphNames.emplace(65, "B");
    retained = makeFont(std::move(spec), charge);
    std::fill(source.begin(), source.end(), 0);
  }
  require(retained('A', charge).contours[0].size() == b.contours[0].size(), "CFF name mapping/ownership changed");
}

Data macFont(unsigned format) {
  auto data = reader_pdf::test::makeTrueTypeFixture();
  const auto count = unsigned(data.at(4)) * 256 + data.at(5);
  for (unsigned index = 0; index < count; ++index) {
    const auto entry = 12 + std::size_t(index) * 16;
    if (get32(data, entry) != 0x636d6170) {
      continue;
    }

    const auto length = format == 0 ? 262u : 10u + 256u * 2u;
    const auto offset = data.size();
    data.resize(offset + 12 + length);
    reader_pdf::test::put32(data, entry + 8, static_cast<std::uint32_t>(offset));
    reader_pdf::test::put32(data, entry + 12, 12 + length);
    reader_pdf::test::put16(data, offset + 2, 1);
    reader_pdf::test::put16(data, offset + 4, 1);
    reader_pdf::test::put32(data, offset + 8, 12);
    reader_pdf::test::put16(data, offset + 12, format);
    reader_pdf::test::put16(data, offset + 14, length);
    if (format == 0) {
      data.at(offset + 18 + 'A') = 1;
      data.at(offset + 18 + 142) = 2;
    } else {
      reader_pdf::test::put16(data, offset + 20, 256);
      reader_pdf::test::put16(data, offset + 22 + 'A' * 2, 1);
      reader_pdf::test::put16(data, offset + 22 + 142 * 2, 2);
    }

    return data;
  }

  throw std::runtime_error("Missing cmap fixture");
}

void macCmap(const Charge &charge) {
  for (auto format : {0u, 6u}) {
    FontSpec spec;
    spec.truetype = macFont(format);
    spec.pdfEncoding = true;
    const auto mapped = makeFont(spec, charge);
    checkOutline(mapped('A', charge));
    checkOutline(mapped(0xe9, charge));
    error(
      [&] {
        mapped(0x410, charge);
      },
      ErrorCode::UNSUPPORTED);

    spec.pdfEncoding = false;
    const auto builtin = makeFont(spec, charge);
    checkOutline(builtin(142, charge));

    spec.basicProfile = true;
    error(
      [&] {
        makeFont(spec, charge);
      },
      ErrorCode::UNSUPPORTED);
  }
}

void runTests() {
  std::size_t work = 0, bytes = 0;
  const Charge charge = [&](std::size_t w, std::size_t b) {
    work += w;
    bytes += b;
  };
  cffFonts(charge);
  const char *names[]{"Helvetica",   "Helvetica-Bold", "Helvetica-Oblique", "Helvetica-BoldOblique",
                      "Courier",     "Courier-Bold",   "Courier-Oblique",   "Courier-BoldOblique",
                      "Times-Roman", "Times-Bold",     "Times-Italic",      "Times-BoldItalic"};

  for (const auto *name : names) {
    FontSpec spec;
    spec.base = name;
    const auto font = makeFont(std::move(spec), charge);

    for (unsigned code = 33; code <= 126; ++code) {
      checkOutline(font(code, charge));
    }

    for (char code : std::string_view{"gjpqy"}) {
      const auto glyph = font(code, charge);
      bool descends = false;
      for (const auto &contour : glyph.contours) {
        for (auto point : contour) {
          descends |= point.y < -.15;
        }
      }
      require(descends, "Missing lowercase descender");
    }

    standardRasterContracts(font,
                            std::string_view{name}.find("Italic") != std::string_view::npos ||
                              std::string_view{name}.find("Oblique") != std::string_view::npos,
                            charge);
    if (std::string_view{name}.starts_with("Courier")) {
      const auto width = [&](char code) {
        const auto glyph = font(code, charge);
        double first = 10, last = -10;

        for (const auto &contour : glyph.contours) {
          for (auto point : contour) {
            first = std::min(first, point.x);
            last = std::max(last, point.x);
          }
        }

        return last - first;
      };

      require(width('0') + .05 < width('O'), "Monospaced zero is indistinguishable from capital O");
    }

    require(font(32, charge).contours.empty(), "Space is visible");
    error(
      [&] {
        font(0x410, charge);
      },
      ErrorCode::UNSUPPORTED);
  }

  FontSpec helveticaSpec;
  helveticaSpec.base = "Helvetica";
  const auto helvetica = makeFont(helveticaSpec, charge);
  require(std::abs(helvetica('A', charge).advance - .667) < 1e-10, "Wrong Helvetica standard width");
  require(std::abs(helvetica('i', charge).advance - .222) < 1e-10, "Wrong Helvetica narrow width");
  require(std::abs(helvetica(39, charge).advance - .191) < 1e-10, "Apostrophe did not use Unicode quotesingle");
  FontSpec timesSpec;
  timesSpec.base = "Times-Roman";
  const auto times = makeFont(timesSpec, charge);
  require(std::abs(times('A', charge).advance - .722) < 1e-10, "Wrong Times-Roman standard width");

  const auto beforeFailure = helvetica('S', charge);
  unsigned calls{};
  bool callbackFailure{};
  try {
    helvetica('S', [&](std::size_t, std::size_t) {
      if (++calls == 7) {
        throw std::logic_error("Mid-glyph budget callback");
      }
    });
  } catch (const std::logic_error &) {
    callbackFailure = true;
  }

  require(callbackFailure, "Glyph did not propagate a mid-outline callback failure");

  const auto afterFailure = helvetica('S', charge);
  require(beforeFailure.advance == afterFailure.advance &&
            beforeFailure.contours.size() == afterFailure.contours.size(),
          "Failed glyph changed the reusable font");

  for (std::size_t i = 0; i < beforeFailure.contours.size(); ++i) {
    const auto &left = beforeFailure.contours[i], &right = afterFailure.contours[i];
    require(left.size() == right.size(), "Failed glyph changed its point count");

    for (std::size_t j = 0; j < left.size(); ++j) {
      require(left[j].x == right[j].x && left[j].y == right[j].y, "Failed glyph changed its outline");
    }
  }

  const auto closedD = helvetica('D', charge);
  Image dOutline{128, 128, std::vector<std::uint8_t>(128 * 128 * 3, 255)};
  Shape dShape;
  dShape.contours = closedD.contours;
  dShape.clip = {0, 0, 1, 1};
  dShape.stroke = true;
  dShape.lineWidth = .012;
  paintShape(dOutline, dShape, Matrix{128, 0, 0, 128, 0, 0}, charge);
  // Sample the base of the left stem at its centerline (0.0825 em).
  require(dOutline.pixels.at(10 * 3) == 255, "Closed D outline exposes an internal end cap");

  FontSpec absent;
  absent.base = "Unknown";
  error(
    [&] {
      makeFont(absent, charge);
    },
    ErrorCode::UNSUPPORTED);

  for (bool fullUnicode : {false, true}) {
    FontSpec spec;
    spec.truetype = reader_pdf::test::makeTrueTypeFixture(fullUnicode);
    const auto font = makeFont(std::move(spec), charge);
    const auto arch = font('A', charge);
    checkOutline(arch);
    require(std::abs(arch.advance - .7) < 1e-10, "Wrong hmtx advance");
    double top = 0;

    for (auto point : arch.contours[0]) {
      top = std::max(top, point.y);
    }

    require(std::abs(top - .5) < 1e-10, "Quadratic arch not flattened correctly");
    const auto composite = font('B', charge);
    checkOutline(composite);
    require(std::abs(composite.contours[0][0].x - .1) < 1e-10, "Wrong composite offset");
    require(std::abs(composite.contours[0][0].y - .05) < 1e-10, "Wrong composite vertical offset");
    checkOutline(font(0xe9, charge));
    error(
      [&] {
        font('Z', charge);
      },
      ErrorCode::UNSUPPORTED);
    error(
      [&] {
        font(0xd800, charge);
      },
      ErrorCode::UNSUPPORTED);

    if (fullUnicode) {
      checkOutline(font(0x1f600, charge));
    }
  }

  FontSpec punct;
  punct.base = "Helvetica";
  const auto punctuation = makeFont(punct, charge);
  for (const auto code : {0x2013u, 0x2014u, 0x2022u, 0xb0u, 0xabu, 0xbbu, 0x2018u, 0x2019u, 0x201cu, 0x201du, 0x2020u,
                          0x2021u, 0xc5u, 0xe7u, 0xe9u}) {
    checkOutline(punctuation(code, charge));
  }
  punct.basicProfile = true;
  error(
    [&] {
      makeFont(punct, charge)(0x2014, charge);
    },
    ErrorCode::UNSUPPORTED);

  FontSpec bulletCff;
  bulletCff.cff = reader_pdf::test::makeCff();
  bulletCff.pdfEncoding = true;
  bulletCff.winAnsi = true;
  const std::uint8_t charset[] = {0, 0, 34, 0, 35};
  const auto table = std::search(bulletCff.cff.begin(), bulletCff.cff.end(), std::begin(charset), std::end(charset));
  require(table != bulletCff.cff.end(), "Missing CFF charset fixture");
  const auto bulletSid = std::find(std::begin(CFF_STANDARD_STRINGS), std::end(CFF_STANDARD_STRINGS), "bullet") -
                         std::begin(CFF_STANDARD_STRINGS);
  table[1] = static_cast<std::uint8_t>(bulletSid >> 8);
  table[2] = static_cast<std::uint8_t>(bulletSid);
  const auto cffBullet = makeFont(bulletCff, charge);
  for (const auto code : {127u, 129u, 141u, 143u, 144u, 157u}) {
    require(winAnsiScalar(code) == 0x2022, "WinAnsi bullet slot");
    checkOutline(cffBullet(code, charge));
  }
  require(winAnsiScalar(12) == 0, "WinAnsi control slot must remain undefined");

  FontSpec expert;
  expert.cff = reader_pdf::test::makeCff();
  cff::Cursor cursor{expert.cff, 4};
  (void)cff::index(cursor, charge);
  const auto tops = cff::index(cursor, charge);
  require(tops.size() == 1 && tops[0].size() >= 12 && tops[0][6] == 29 && tops[0][11] == 16,
          "Expected fixed-width CFF Encoding operand");
  const auto encoding = static_cast<std::size_t>(tops[0].data() - expert.cff.data()) + 7;
  reader_pdf::test::put32(expert.cff, encoding, 1);
  expert.pdfEncoding = true;
  const auto overridden = makeFont(expert, charge);
  checkOutline(overridden('A', charge));
  require(overridden('A', charge).contours[0].size() == 5, "PDF encoding selected the wrong CFF glyph");
  expert.pdfEncoding = false;
  expert.glyphNames.emplace(1, "B");
  const auto difference = makeFont(expert, charge);
  checkOutline(difference(1, charge));
  require(difference(1, charge).contours[0].size() > 10, "Differences did not select the curved CFF glyph");
  error(
    [&] {
      difference('A', charge);
    },
    ErrorCode::UNSUPPORTED);
  expert.basicProfile = true;
  error(
    [&] {
      makeFont(expert, charge);
    },
    ErrorCode::UNSUPPORTED);

  macCmap(charge);

  FontSpec identity;
  identity.identity = true;
  identity.truetype = reader_pdf::test::makeTrueTypeFixture();
  const auto identityFont = makeFont(std::move(identity), charge);
  checkOutline(identityFont(3, charge));
  error(
    [&] {
      identityFont(0, charge);
    },
    ErrorCode::UNSUPPORTED);
  error(
    [&] {
      identityFont(65535, charge);
    },
    ErrorCode::UNSUPPORTED);

  // Prefix truncation covers every access boundary in sfnt directories/tables.
  const auto original = reader_pdf::test::makeTrueTypeFixture();

  for (std::size_t length = 0; length < original.size(); ++length) {
    FontSpec truncated;
    truncated.truetype.assign(original.begin(), original.begin() + length);
    truncated.base = "Unknown";

    try {
      makeFont(std::move(truncated), charge);
    } catch (const Error &) {
      continue;
    }

    throw std::runtime_error("Truncated sfnt was accepted");
  }

  // A real blank glyph can have a header, without instructionLength or points.
  FontSpec blank;
  blank.truetype = reader_pdf::test::makeTrueTypeFixture();
  const auto blankLoca = tableOffset(blank.truetype, 0x6c6f6361);
  const auto blankGlyf = tableOffset(blank.truetype, 0x676c7966);
  reader_pdf::test::put32(blank.truetype, blankLoca + 8, 10);
  reader_pdf::test::put16(blank.truetype, blankGlyf, 0);
  const auto blankFont = makeFont(std::move(blank), charge);
  require(blankFont('A', charge).contours.empty(), "Header-only blank glyph was rejected");
  require(std::abs(blankFont('A', charge).advance - .7) < 1e-10, "Blank glyph lost its advance");

  FontSpec bearingSpec;
  bearingSpec.truetype = reader_pdf::test::makeTrueTypeFixture();
  const auto bearingGlyf = tableOffset(bearingSpec.truetype, 0x676c7966);
  // Translate the arch by 100 design units while leaving lsb at zero.
  reader_pdf::test::put16(bearingSpec.truetype, bearingGlyf + 2, 100);
  reader_pdf::test::put16(bearingSpec.truetype, bearingGlyf + 17, 100);
  const auto bearingFont = makeFont(std::move(bearingSpec), charge);
  require(std::abs(bearingFont('A', charge).contours[0][0].x) < 1e-10, "hmtx lsb origin was ignored");

  FontSpec repeated;
  repeated.truetype = reader_pdf::test::makeTrueTypeFixture();
  const auto repeatedGlyf = tableOffset(repeated.truetype, 0x676c7966);
  repeated.truetype.at(repeatedGlyf + 14) = 9;
  repeated.truetype.at(repeatedGlyf + 15) = 3;
  const auto repeatedFont = makeFont(std::move(repeated), charge);
  error(
    [&] {
      repeatedFont('A', charge);
    },
    ErrorCode::INVALID);

  FontSpec cyclic;
  cyclic.truetype = reader_pdf::test::makeTrueTypeFixture();
  const auto cyclicLoca = tableOffset(cyclic.truetype, 0x6c6f6361);
  const auto cyclicGlyf = tableOffset(cyclic.truetype, 0x676c7966);
  const auto compositeOffset = get32(cyclic.truetype, cyclicLoca + 8);
  reader_pdf::test::put16(cyclic.truetype, cyclicGlyf + compositeOffset + 12, 2);
  const auto cyclicFont = makeFont(std::move(cyclic), charge);
  error(
    [&] {
      cyclicFont('B', charge);
    },
    ErrorCode::LIMIT);

  FontSpec badAddress;
  badAddress.truetype = reader_pdf::test::makeTrueTypeFixture();
  reader_pdf::test::put32(badAddress.truetype, 20, 0xffffffff);
  error(
    [&] {
      makeFont(std::move(badAddress), charge);
    },
    ErrorCode::INVALID);

  bool denied = false;
  const Charge deny = [&](std::size_t, std::size_t) {
    denied = true;
    throw Error(ErrorCode::LIMIT, "Test budget denial");
  };
  FontSpec deniedSpec;
  deniedSpec.truetype = reader_pdf::test::makeTrueTypeFixture();
  error(
    [&] {
      makeFont(std::move(deniedSpec), deny);
    },
    ErrorCode::LIMIT);
  error(
    [&] {
      identityFont(1, deny);
    },
    ErrorCode::LIMIT);
  require(denied && work > 0 && bytes > 0, "Charge was not called");
  std::cout << "PASS standard ASCII, cmap4/12, quadratic/composite/all-off/blank outlines, identity, truncation, "
               "repeat/cycle/offset rejection, budget; "
            << work << " work, " << bytes << " logical bytes\n";
}

} // namespace

int main() {
  try {
    runTests();
  } catch (const std::exception &failure) {
    std::cerr << failure.what() << '\n';
    return 1;
  }

  return 0;
}
