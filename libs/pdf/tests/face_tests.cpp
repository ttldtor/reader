// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "syntax.hpp"
#include "test_cff_fixture.hpp"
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
  source.assign(source.size(), '\0');
  check(face("A").glyph == letter.glyph);

  dictionary = parse("<< /Subtype /Type1 /BaseFont /Helvetica "
                     "/Encoding << /BaseEncoding /WinAnsiEncoding /Differences [65 /B] >> >>")
                 .dictionary;
  face = loadFace(resources, dictionary);
  check(face("A").utf8 == "B");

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
