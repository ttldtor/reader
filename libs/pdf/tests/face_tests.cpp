// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "syntax.hpp"
#include "test_cff_fixture.hpp"
#include "test_font_fixture.hpp"
#include <iostream>
#include <stdexcept>
using namespace reader_pdf;
using namespace reader_pdf::detail;

void check(bool value) {
  if (!value)
    throw std::runtime_error("face test failed");
}

Value namedValue(std::string name) {
  Value v;
  v.kind = Kind::NAME;
  v.text = std::move(name);
  return v;
}

void embeddedCff() {
  using namespace reader_pdf::test;
  const auto fontData = makeCff();
  std::string source(fontData.begin(), fontData.end());
  const std::string map = "begincmap 2 beginbfchar <41> <0042> <0020> <0020> endbfchar endcmap";
  const auto mapOffset = source.size();
  source += map;
  const auto trueType = makeTrueTypeFixture();
  const auto trueTypeOffset = source.size();
  source.append(trueType.begin(), trueType.end());
  Budget budget;
  Inflate inflate;
  std::map<std::size_t, Object> objects;
  auto parse = [&](std::string_view text) {
    return Lexer(text, budget).parse();
  };
  Object program;
  program.value = parse("<< /Subtype /Type1C >>");
  program.stream = true;
  program.streamLength = fontData.size();
  objects.emplace(1, std::move(program));
  Object mapping;
  mapping.stream = true;
  mapping.streamOffset = mapOffset;
  mapping.streamLength = map.size();
  objects.emplace(2, std::move(mapping));
  Object sfnt;
  sfnt.stream = true;
  sfnt.streamOffset = trueTypeOffset;
  sfnt.streamLength = trueType.size();
  objects.emplace(3, std::move(sfnt));
  Resources resources{budget, inflate, std::span(reinterpret_cast<const std::uint8_t *>(source.data()), source.size()),
                      [&](const Value &v) -> const Value & {
                        return v.kind == Kind::REFERENCE ? objects.at(v.ref.object).value : v;
                      },
                      [&](const Value &v) -> const Object & {
                        return objects.at(v.ref.object);
                      }};
  auto dictionary = parse("<< /Subtype /Type1 /BaseFont /Embedded "
                          "/FontDescriptor << /FontFile3 1 0 R >> "
                          "/Encoding << /BaseEncoding /WinAnsiEncoding /Differences [65 /B] >> "
                          "/FirstChar 65 /Widths [720] /ToUnicode 2 0 R >>")
                      .dictionary;
  auto face = loadFace(resources, dictionary);
  const auto letter = face("A");
  check(letter.consumed == 1 && letter.utf8 == "B" && letter.glyph->contours[0].size() > 10);
  check(std::abs(letter.glyph->advance - .720) < 1e-10);
  const auto latin = parse("<< /Subtype /TrueType /BaseFont /Test /Encoding /WinAnsiEncoding "
                           "/FontDescriptor << /FontFile2 3 0 R >> /FirstChar 233 /Widths [800] >>")
                       .dictionary;
  const auto accent = loadFace(resources, latin)("\xe9");
  check(accent.utf8 == "\xc3\xa9" && accent.glyph->advance == .8 && !accent.glyph->contours.empty());

  const auto implicitDifference = parse("<< /Subtype /TrueType /BaseFont /Test /Encoding "
                                        "<< /Differences [65 /B] >> /FontDescriptor << /FontFile2 3 0 R >> >>").dictionary;
  const auto changed = loadFace(resources, implicitDifference)("A");
  check(changed.utf8 == "B" && changed.glyph->advance == .8);

  const auto mac = parse("<< /Subtype /TrueType /BaseFont /Test /Encoding /MacRomanEncoding "
                         "/FontDescriptor << /FontFile2 3 0 R >> /FirstChar 142 /Widths [810] >>")
                     .dictionary;
  const auto macFace = loadFace(resources, mac);
  const auto macAccent = macFace(std::string(1, char(142)));
  check(macAccent.utf8 == "\xc3\xa9" && macAccent.glyph->advance == .810 && !macAccent.glyph->contours.empty());
  check(macFace("A").utf8 == "A");

  const auto macDifference = parse("<< /Subtype /TrueType /BaseFont /Test /Encoding "
                                   "<< /BaseEncoding /MacRomanEncoding /Differences [142 /A] >> "
                                   "/FontDescriptor << /FontFile2 3 0 R >> >>")
                               .dictionary;
  check(loadFace(resources, macDifference)(std::string(1, char(142))).utf8 == "A");

  const auto noUnicode = parse("<< /Subtype /Type0 /BaseFont /Test /Encoding /Identity-H "
                               "/DescendantFonts [<< /Subtype /CIDFontType2 /BaseFont /Test /CIDToGIDMap /Identity "
                               "/FontDescriptor << /FontFile2 3 0 R >> >>] >>")
                           .dictionary;
  const auto unmapped = loadFace(resources, noUnicode)(std::string("\x00\x01", 2));
  check(unmapped.consumed == 2 && unmapped.utf8 == "\xef\xbf\xbd" && !unmapped.glyph->contours.empty());

  source.assign(source.size(), '\0');
  check(face("A").glyph == letter.glyph);

  dictionary = parse("<< /Subtype /Type1 /BaseFont /Helvetica "
                     "/Encoding << /BaseEncoding /WinAnsiEncoding /Differences [65 /B] >> >>")
                 .dictionary;
  face = loadFace(resources, dictionary);
  check(face("A").utf8 == "B");

  dictionary = parse("<< /Subtype /TrueType /BaseFont /MissingFont /Encoding /WinAnsiEncoding "
                     "/FirstChar 32 /Widths [250] >>")
                 .dictionary;
  face = loadFace(resources, dictionary);
  check(face(" ").utf8 == " " && face(" ").glyph->contours.empty() && face(" ").glyph->advance == .25);
  bool visibleRejected{};
  try {
    face("A");
  } catch (const Error &e) {
    visibleRejected = e.code() == ErrorCode::UNSUPPORTED;
  }
  check(visibleRejected);

  dictionary = parse("<< /Subtype /TrueType /BaseFont /Arial,Bold /Encoding /WinAnsiEncoding "
                     "/FirstChar 65 /Widths [720] >>")
                 .dictionary;
  face = loadFace(resources, dictionary);
  check(face("A").utf8 == "A" && !face("A").glyph->contours.empty() && face("A").glyph->advance == .720);
  check(face(" ").glyph->advance == .25);
  check(!face(std::string(1, char(167))).glyph->contours.empty());
  check(face(std::string(1, char(12))).utf8 == "\xef\xbf\xbd" &&
        face(std::string(1, char(12))).glyph->contours.size() == 2);
  check(face(std::string(1, char(141))).utf8 == "\xe2\x80\xa2");

  for (const auto *alias : {"Century-Light", "AB260+Century-Light", "FranklinGothic-DemiCndItal",
                            "NewCenturySchlbk-Roman", "Calibri,Bold", "Times New Roman,Italic"}) {
    auto aliased = dictionary;
    aliased["Subtype"] = namedValue("Type1");
    aliased["BaseFont"] = namedValue(alias);
    check(!loadFace(resources, aliased)("A").glyph->contours.empty());
  }

  auto limited = resources.budget.limits;
  resources.budget.limits.basicStructureOnly = true;
  bool substitutionDeclined{};
  try {
    loadFace(resources, dictionary);
  } catch (const Error &error) {
    substitutionDeclined = error.code() == ErrorCode::UNSUPPORTED;
  }
  resources.budget.limits = limited;
  check(substitutionDeclined);

  dictionary = parse("<< /Subtype /Type1 /BaseFont /Symbol "
                     "/Encoding << /BaseEncoding /WinAnsiEncoding /Differences [31 /minus] >> "
                     "/FirstChar 31 /Widths [549] >>")
                 .dictionary;
  face = loadFace(resources, dictionary);
  check(face(std::string(1, char(31))).utf8 == "\xe2\x88\x92" &&
        face(std::string(1, char(31))).glyph->contours.size() == 1);

  dictionary = parse("<< /Subtype /Type1 /BaseFont /ZapfDingbats "
                     "/Encoding << /Differences [1 /a73] >> /FirstChar 1 /Widths [761] >>")
                 .dictionary;
  const auto square = loadFace(resources, dictionary)(std::string(1, char(1)));
  check(square.utf8 == "\xe2\x96\xa0" && square.glyph->contours.size() == 1 && square.glyph->advance == .761);

  dictionary = parse("<< /Subtype /Type1 /BaseFont /Symbol "
                     "/Encoding << /Differences [1 /Ifraktur /approxequal] >> >>")
                 .dictionary;
  const auto math = loadFace(resources, dictionary);
  check(math(std::string(1, char(1))).utf8 == "\xe2\x84\x91" && !math(std::string(1, char(1))).glyph->contours.empty());
  check(math(std::string(1, char(2))).utf8 == "\xe2\x89\x88" && !math(std::string(1, char(2))).glyph->contours.empty());

  dictionary = parse("<< /Subtype /Type1 /BaseFont /Symbol >>").dictionary;
  check(!loadFace(resources, dictionary)(std::string(1, char(211))).glyph->contours.empty());

  auto invalid = parse("<< /Subtype /Type1 /BaseFont /Helvetica "
                       "/Encoding << /Differences [/A] >> >>")
                   .dictionary;
  bool rejected{};
  try {
    loadFace(resources, invalid);
  } catch (const Error &e) {
    rejected = e.code() == ErrorCode::INVALID;
  }
  check(rejected);
}

int main() {
  embeddedCff();
  Budget budget;
  Inflate inflate;
  Resources resources{budget,
                      inflate,
                      {},
                      [](const Value &v) -> const Value & {
                        return v;
                      },
                      [](const Value &) -> const Object & {
                        throw Error(ErrorCode::INVALID, "unexpected stream");
                      }};
  Dictionary font{{"Subtype", namedValue("Type1")}, {"BaseFont", namedValue("Helvetica")}};
  auto face = loadFace(resources, font);
  auto letter = face("A");
  check(letter.consumed == 1 && letter.utf8 == "A");
  font["Encoding"] = namedValue("WinAnsiEncoding");
  face = loadFace(resources, font);
  letter = face("A");
  check(letter.utf8 == "A");
  font["Encoding"] = namedValue("StandardEncoding");
  face = loadFace(resources, font);
  check(face("'").utf8 == "'" && !face("'").glyph->contours.empty());
  check(face(std::string(1, char(96))).utf8 == std::string(1, char(96)));
  font["Encoding"] = namedValue("Unknown");
  bool unsupported = false;
  try {
    loadFace(resources, font);
  } catch (const Error &e) {
    unsupported = e.code() == ErrorCode::UNSUPPORTED;
  }
  check(unsupported);
  std::cout << "face tests passed\n";
}
