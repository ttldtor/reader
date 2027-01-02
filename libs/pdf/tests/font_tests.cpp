// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/content.hpp"
#include "test_font_fixture.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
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

void runTests() {
  std::size_t work = 0, bytes = 0;
  const Charge charge = [&](std::size_t w, std::size_t b) {
    work += w;
    bytes += b;
  };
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

  // Mutate every byte in the original sfnt under a strict admission budget. This
  // covers corrupt counts/offsets without trusting malformed allocation requests.
  for (std::size_t offset = 0; offset < original.size(); ++offset) {
    for (auto replacement : {std::uint8_t(0), std::uint8_t(255)}) {
      FontSpec mutated;
      mutated.truetype = original;
      mutated.truetype[offset] = replacement;
      std::size_t usedWork = 0, usedBytes = 0;
      const Charge bounded = [&](std::size_t w, std::size_t b) {
        if (w > 100000 - usedWork || b > 4 * 1024 * 1024 - usedBytes) {
          throw Error(ErrorCode::LIMIT, "Mutation budget exhausted");
        }

        usedWork += w;
        usedBytes += b;
      };

      try {
        const auto font = makeFont(std::move(mutated), bounded);
        font('A', bounded);
        font('B', bounded);
      } catch (const Error &) {
        // Rejection is expected; crashes, hangs and foreign exceptions are not.
      }
    }
  }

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
               "repeat/cycle/offset rejection, bounded byte mutations, budget; "
            << work << " work, " << bytes << " logical bytes\n";
}

void realFont(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  require(bool(input), "Could not open local font");
  FontSpec spec;
  spec.truetype = Data(std::istreambuf_iterator<char>(input), {});
  const auto glyphCount = (unsigned(spec.truetype.at(tableOffset(spec.truetype, 0x6d617870) + 4)) << 8) |
                          spec.truetype.at(tableOffset(spec.truetype, 0x6d617870) + 5);
  FontSpec identitySpec = spec;
  identitySpec.identity = true;
  std::size_t work = 0, bytes = 0;
  const Charge charge = [&](std::size_t w, std::size_t b) {
    require(w <= 100000000 - work && b <= 1000000000 - bytes, "Local font budget exceeded");
    work += w;
    bytes += b;
  };
  const auto font = makeFont(std::move(spec), charge);

  for (auto code : {0x41u, 0x67u, 0xe9u, 0xc5u, 0x410u, 0x44fu, 0x20acu}) {
    checkOutline(font(code, charge));
  }

  const auto allGlyphs = makeFont(std::move(identitySpec), charge);

  for (unsigned id = 1; id < glyphCount; ++id) {
    const auto glyph = allGlyphs(id, charge);
    require(std::isfinite(glyph.advance), "Invalid local glyph advance");

    if (!glyph.contours.empty()) {
      // Some real marks legitimately have zero advance.
      for (const auto &contour : glyph.contours) {
        require(!contour.empty(), "Empty local contour");
        require(contour.front().x == contour.back().x && contour.front().y == contour.back().y,
                "Unclosed local contour");
      }
    }
  }

  std::cout << "PASS local TTF Latin, accents, Cyrillic, euro and " << glyphCount - 1 << " glyph IDs; " << work
            << " work, " << bytes << " logical bytes\n";
}
} // namespace

// Direct build: cl /std:c++23preview /EHsc /Ilibs/pdf/include fonts.cpp pdf.cpp font_tests.cpp
// Optional argument: a local TTF path, never copied into the repository.
int main(int argc, char **argv) {
  try {
    runTests();

    if (argc == 2) {
      realFont(argv[1]);
    } else {
      require(argc == 1, "Usage: font_tests [local.ttf]");
    }
  } catch (const std::exception &failure) {
    std::cerr << failure.what() << '\n';
    return 1;
  }

  return 0;
}
