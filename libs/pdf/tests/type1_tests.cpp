// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "content_fixtures.hpp"
#include "syntax.hpp"
#include "test_type1_fixture.hpp"
#include "type1.hpp"
#include <iostream>

namespace {
using namespace reader_pdf;
using namespace reader_pdf::detail;
using namespace reader_pdf::test;

void check(bool value, const char *text) {
  if (!value) {
    throw std::runtime_error(text);
  }
}

template <class Action> void rejects(Action action, ErrorCode code) {
  try {
    action();
  } catch (const Error &e) {
    check(e.code() == code, "Unexpected Type 1 error category");

    return;
  }

  throw std::runtime_error("Expected Type 1 rejection");
}

Font load(const Type1Fixture &fixture, const Charge &charge = {}, std::map<unsigned, std::string> names = {}) {
  return makeType1(fixture.bytes, fixture.clear, fixture.encrypted, std::move(names), false, false, charge);
}

void ordinary() {
  for (const auto prefix : {-1, 0, 4}) {
    for (const bool hex : {false, true}) {
      const auto fixture = makeType1Fixture({{"A", type1Box()}}, {}, prefix, hex);
      const auto font = load(fixture);
      const auto glyph = font(65, {});
      check(glyph.advance == .6 && glyph.contours.size() == 1, "Type 1 box geometry");
      check(glyph.contours[0].size() == 5 && glyph.contours[0][0].x == .05 &&
              std::abs(glyph.contours[0][2].y - .7) < 1e-10,
            "Type 1 box coordinates");
    }
  }

  check(load(makeType1Fixture({{"A", type1Box()}}, {}, 4, false, "StandardEncoding", "[.001 0 0 .001 0 0]", 20))(65, {})
            .advance == .6,
        "Type 1 subset dictionary capacity");
  const auto font = load(makeType1Fixture({{"A", type1Box()}}, {}, 4, false,
                                          "256 array 0 1 255 {1 index exch /.notdef put} for dup 90 /A put"));
  check(font(90, {}).contours.size() == 1, "Type 1 authored encoding");
  const auto difference = load(makeType1Fixture(), {}, {{90, "A"}});
  check(difference(90, {}).advance == .6, "Type 1 PDF Differences");
  const auto matrix =
    load(makeType1Fixture({{"A", type1Box()}}, {}, 4, false, "StandardEncoding", "[.002 0 0 .001 .1 0]"));
  check(matrix(65, {}).advance == 1.2 && std::abs(matrix(65, {}).contours[0][0].x - .2) < 1e-10, "Type 1 FontMatrix");

  auto division = type1Command({0, 1200, 2}, 1212);
  type1Append(division, type1Command({}, 13));
  type1Append(division, type1Command({}, 14));
  check(load(makeType1Fixture({{"A", division}}))(65, {}).advance == .6, "Type 1 div width");

  auto subr = type1Command({200, 0}, 5);
  type1Append(subr, type1Command({0, 700}, 5));
  type1Append(subr, type1Command({-200, 0}, 5));
  type1Append(subr, type1Command({}, 11));
  auto main = type1Command({50, 600}, 13);
  type1Append(main, type1Command({0, 0}, 21));
  type1Append(main, type1Command({0}, 10));
  type1Append(main, type1Command({}, 14));
  const auto nested = load(makeType1Fixture({{"A", main}}, {subr}));
  check(nested(65, {}).contours[0].size() == 5, "Type 1 subroutine outline");

  auto curve = type1Command({0, 600}, 13);
  type1Append(curve, type1Command({0, 0}, 21));
  type1Append(curve, type1Command({0, 700, 400, 0, 0, -700}, 8));
  type1Append(curve, type1Command({}, 14));
  check(load(makeType1Fixture({{"A", curve}}))(65, {}).contours[0].size() > 10, "Type 1 cubic outline");
}

void accentAndFlex() {
  auto accent = type1Command({0, 600}, 13);
  type1Append(accent, type1Command({0, 300, 700, 65, 194}, 1206));
  const auto composed =
    load(makeType1Fixture({{"A", type1Box()}, {"acute", type1Box()}, {"Aacute", accent}}), {}, {{90, "Aacute"}});
  const auto glyph = composed(90, {});
  check(glyph.contours.size() == 2 && std::abs(glyph.contours[1][0].x - .35) < 1e-10 &&
          std::abs(glyph.contours[1][0].y - .7) < 1e-10,
        "Type 1 seac composition");

  auto flex = type1Command({0, 600}, 13);
  type1Append(flex, type1Command({0, 0}, 21));
  type1Append(flex, type1Command({0, 1}, 1216));
  for (auto p : std::array<Point, 7>{{{0, 20}, {100, 0}, {100, 100}, {100, 0}, {100, 0}, {100, -100}, {100, 0}}}) {
    type1Append(flex, type1Command({int(p.x), int(p.y)}, 21));
    type1Append(flex, type1Command({0, 2}, 1216));
  }
  type1Append(flex, type1Command({50, 600, 20, 3, 0}, 1216));
  type1Append(flex, type1Command({}, 1217));
  type1Append(flex, type1Command({}, 1217));
  type1Append(flex, type1Command({}, 1233));
  type1Append(flex, type1Command({}, 14));
  auto direct = type1Command({0, 600}, 13);
  type1Append(direct, type1Command({0, 0}, 21));
  type1Append(direct, type1Command({100, 20, 100, 100, 100, 0}, 8));
  type1Append(direct, type1Command({100, 0, 100, -100, 100, 0}, 8));
  type1Append(direct, type1Command({}, 14));
  const auto flexGlyph = load(makeType1Fixture({{"A", flex}}))(65, {});
  const auto directGlyph = load(makeType1Fixture({{"A", direct}}))(65, {});
  check(flexGlyph.contours.size() == directGlyph.contours.size(), "Type 1 flex contour count");

  for (std::size_t i = 0; i < flexGlyph.contours.size(); ++i) {
    check(flexGlyph.contours[i].size() == directGlyph.contours[i].size(), "Type 1 flex point count");

    for (std::size_t j = 0; j < flexGlyph.contours[i].size(); ++j) {
      check(flexGlyph.contours[i][j].x == directGlyph.contours[i][j].x &&
              flexGlyph.contours[i][j].y == directGlyph.contours[i][j].y,
            "Type 1 flex differs from its explicit cubic curves");
    }
  }

  auto hint = type1Command({0, 600}, 13);
  type1Append(hint, type1Command({0, 1, 3}, 1216));
  type1Append(hint, type1Command({}, 1217));
  type1Append(hint, type1Command({}, 10));
  type1Append(hint, type1Command({}, 14));
  const auto hintSub = type1Command({}, 11);
  check(load(makeType1Fixture({{"A", hint}}, {hintSub}))(65, {}).advance == .6, "Type 1 hint replacement");
}

void contracts() {
  const auto fixture = makeType1Fixture();
  rejects(
    [&] {
      (void)makeType1(fixture.bytes, fixture.bytes.size() + 1, 4, {}, false, false, {});
    },
    ErrorCode::INVALID);
  rejects(
    [&] {
      (void)load(fixture)(66, {});
    },
    ErrorCode::UNSUPPORTED);
  auto truncated = fixture;
  truncated.bytes.pop_back();
  rejects(
    [&] {
      (void)load(truncated);
    },
    ErrorCode::INVALID);

  auto recursive = type1Command({0}, 10);
  type1Append(recursive, type1Command({}, 11));
  auto main = type1Command({0, 600}, 13);
  type1Append(main, type1Command({0}, 10));
  type1Append(main, type1Command({}, 14));
  rejects(
    [&] {
      (void)load(makeType1Fixture({{"A", main}}, {recursive}))(65, {});
    },
    ErrorCode::LIMIT);

  auto unknown = type1Command({0, 600}, 13);
  type1Append(unknown, type1Command({0, 4}, 1216));
  type1Append(unknown, type1Command({}, 14));
  rejects(
    [&] {
      (void)load(makeType1Fixture({{"A", unknown}}))(65, {});
    },
    ErrorCode::UNSUPPORTED);

  struct Marker {};

  const Charge stopped = [](std::size_t, std::size_t) {
    throw Marker{};
  };
  bool escaped = false;

  try {
    (void)load(fixture, stopped);
  } catch (const Marker &) {
    escaped = true;
  }

  check(escaped, "Type 1 callback exception changed");
  std::size_t work{}, storage{};
  auto font = load(fixture, [&](std::size_t w, std::size_t s) {
    work += w;
    storage += s;
  });
  const auto originalWork = work;
  const auto glyph = font(65, {});
  check(work == originalWork && storage > 1000 && !glyph.contours.empty(), "Type 1 retained preparation callback");
  escaped = false;

  try {
    (void)font(65, stopped);
  } catch (const Marker &) {
    escaped = true;
  }

  check(escaped, "Type 1 glyph callback exception changed");

  Budget limited;
  limited.limits.maxWorkUnits = 1;
  rejects(
    [&] {
      (void)font(65, [&](std::size_t work, std::size_t storage) {
        limited.charge(work);
        limited.allocate(storage);
      });
    },
    ErrorCode::LIMIT);

  std::stop_source cancellation;
  Budget cancelledBudget;
  cancelledBudget.stop = cancellation.get_token();
  cancellation.request_stop();
  rejects(
    [&] {
      (void)font(65, [&](std::size_t work, std::size_t storage) {
        cancelledBudget.charge(work);
        cancelledBudget.allocate(storage);
      });
    },
    ErrorCode::CANCELLED);

  auto transient = fixture;
  auto retained = makeType1(std::move(transient.bytes), transient.clear, transient.encrypted, {}, false, false, {});
  transient = {};
  font = {};
  check(retained(65, {}).contours.size() == 1, "Type 1 retained borrowed source data");
}

void pdfIntegration() {
  const auto fixture = makeType1Fixture();
  const std::string commands = "BT /F 10 Tf 2 2 Td (A) Tj ET";
  const auto data = classic(
    {"<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 20 20] >>",
     "<< /Type /Page /Parent 2 0 R /Resources << /Font << /F 5 0 R >> >> /Contents 4 0 R >>", streamBytes(commands),
     "<< /Type /Font /Subtype /Type1 /BaseFont /OriginalFixture /Encoding /StandardEncoding /FirstChar 65 /Widths "
     "[720] /FontDescriptor 6 0 R >>",
     "<< /Type /FontDescriptor /FontName /OriginalFixture /FontFile 7 0 R >>",
     streamBytes(std::string(fixture.bytes.begin(), fixture.bytes.end()),
                 "/Length1 " + std::to_string(fixture.clear) + " /Length2 " + std::to_string(fixture.encrypted) +
                   " /Length3 0")});
  auto document = Document::open({data.begin(), data.end()});
  check(document.pageText(0) == "A", "Type 1 PDF text");
  const auto image = document.renderPage(0, 200, 200);
  check(std::count(image.pixels.begin(), image.pixels.end(), 0) > 2000, "Type 1 PDF ink");
  Limits basic;
  basic.basicStructureOnly = true;
  rejects(
    [&] {
      (void)Document::open({data.begin(), data.end()}, basic);
    },
    ErrorCode::UNSUPPORTED);
}
} // namespace

int main() {
  try {
    ordinary();
    accentAndFlex();
    contracts();
    pdfIntegration();
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
