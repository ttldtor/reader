// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/formats/rtf_hex.hpp"
#include "reader/document.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <source_location>

namespace {
using namespace reader;
namespace fs = std::filesystem;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-rtf-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create RTF fixture directory");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root.parent_path() == fs::temp_directory_path() && root.filename().string().starts_with("reader-rtf-tests-")) {
      fs::remove_all(root, ignored);
    }
  }

  fs::path write(std::string_view bytes) {
    const auto path = root / ("book-" + std::to_string(next++) + ".rtf");
    std::ofstream output(path, std::ios::binary | std::ios::trunc);

    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    check(static_cast<bool>(output), "Cannot write original RTF fixture");

    return path;
  }

private:
  fs::path root;
  unsigned next{};
};

std::string rtf(std::string_view body, std::string_view header = {}) {
  return "{\\rtf1\\ansi" + std::string(header) + " " + std::string(body) + "}";
}

std::string blockText(const Document &document, std::size_t index) {
  std::string result;

  if (const auto *paragraph = std::get_if<Paragraph>(&document.blocks.at(index))) {
    for (const auto &span : paragraph->spans) {
      result += span.text;
    }
  }

  return result;
}

std::string allText(const Document &document) {
  std::string result;

  for (std::size_t index = 0; index < document.blocks.size(); ++index) {
    result += blockText(document, index);
    result += '\n';
  }

  return result;
}

void rejects(const std::function<void()> &call, ErrorCode expected = ErrorCode::INVALID_DOCUMENT) {
  try {
    call();
  } catch (const ReaderError &error) {
    if (error.code != expected) {
      throw std::runtime_error("Wrong RTF error category: " + std::string(error.what()));
    }

    return;
  }

  throw std::runtime_error("Expected RTF rejection");
}

void paragraphMetrics(Fixtures &fixtures) {
  const auto near = [](double actual, double expected,
                       std::source_location location = std::source_location::current()) {
    if (!(std::abs(actual - expected) < 0.000001)) {
      throw std::runtime_error("RTF paragraph metric conversion: actual=" + std::to_string(actual) +
                               " expected=" + std::to_string(expected) + " at line " + std::to_string(location.line()));
    }
  };

  const auto document =
    loadBook(fixtures.write(rtf(R"(\li2000\ri1000\fi400\sb240\sa120\fs24\sl240\slmult0 first {\fs48 big} last\par)"
                                R"(\pard reset\par{\li4000\fi-400 scoped\par}after\par)",
                                R"(\paperw10000\margl1000\margr1000)")));

  check(document.blocks.size() == 4 && blockText(document, 0) == "first big last",
        "Character font changes do not split a paragraph or change its initial geometry");

  const auto &geometry = std::get<Paragraph>(document.blocks[0]).geometry;

  near(geometry.leftInset, 0.25);
  near(geometry.rightInset, 0.125);
  near(geometry.firstLineIndent, 0.05);
  near(geometry.spaceBefore, 1.0);
  near(geometry.spaceAfter, 0.5);
  check(std::get<Paragraph>(document.blocks[1]).geometry == ParagraphGeometry{}, "pard resets paragraph metrics");
  near(std::get<Paragraph>(document.blocks[2]).geometry.leftInset, 0.5);
  near(std::get<Paragraph>(document.blocks[2]).geometry.firstLineIndent, -0.05);
  check(std::get<Paragraph>(document.blocks[3]).geometry == ParagraphGeometry{}, "Group paragraph metrics do not leak");

  const auto styled =
    loadBook(fixtures.write(rtf(R"(\s1 inherited\par\s0 base\par\pard normal)",
                                R"(\paperw10000\margl1000\margr1000{\stylesheet{\s0\li800\sb240\fs24 Normal;})"
                                R"({\s1\sbasedon0\ri1600\fi-400\sb0 Indented;}})")));

  const auto &inherited = std::get<Paragraph>(styled.blocks[0]).geometry;

  near(inherited.leftInset, 0.1);
  near(inherited.rightInset, 0.2);
  near(inherited.firstLineIndent, -0.05);
  near(inherited.spaceBefore, 0);
  const auto &base = std::get<Paragraph>(styled.blocks[1]).geometry;

  near(base.leftInset, 0.1);
  near(base.rightInset, 0);
  near(base.firstLineIndent, 0);
  near(base.spaceBefore, 1);
  check(std::get<Paragraph>(styled.blocks[2]).geometry == ParagraphGeometry{}, "Style metrics reset with pard");

  const auto direct = loadBook(fixtures.write(
    rtf(R"(\pard\li1600\fi0\sb480\fs48\s1 before\par\pard\s1\li1600\fi0\sb480\fs48 after\par)"
        R"(\pard\s1 reset\par{\li800\s0 scoped\par}\s1 restored\par\plain\s1 plain)",
        R"(\paperw10000\margl1000\margr1000{\stylesheet{\s0 Normal;}{\s1\li400\fi400\sb240\fs24 Indented;}})")));

  for (const auto index : {0u, 1u}) {
    const auto &value = std::get<Paragraph>(direct.blocks[index]).geometry;

    near(value.leftInset, 0.2);
    near(value.firstLineIndent, 0);
    near(value.spaceBefore, 1);
  }

  near(std::get<Paragraph>(direct.blocks[2]).geometry.leftInset, 0.05);
  near(std::get<Paragraph>(direct.blocks[2]).geometry.spaceBefore, 0.5);
  near(std::get<Paragraph>(direct.blocks[3]).geometry.leftInset, 0.1);
  near(std::get<Paragraph>(direct.blocks[4]).geometry.leftInset, 0.05);
  near(std::get<Paragraph>(direct.blocks[5]).geometry.spaceBefore, 1);

  const auto sections = loadBook(fixtures.write(
    rtf(R"(\li800 document\par\sectd\pgwsxn6000 section\par\sectd reset)", R"(\paperw10000\margl1000\margr1000)")));

  near(std::get<Paragraph>(sections.blocks[0]).geometry.leftInset, 0.1);
  near(std::get<Paragraph>(sections.blocks[1]).geometry.leftInset, 0.2);
  near(std::get<Paragraph>(sections.blocks[2]).geometry.leftInset, 0.1);

  const auto lines =
    loadBook(fixtures.write(rtf(R"(\fs24\sb240\sl120 minimum\par\sl-120 exact\par\sl480\slmult1 multiple\par)"
                                R"(\pard\fs-1\sb240 fallback\par\fs48\plain plain)",
                                {})));

  near(std::get<Paragraph>(lines.blocks[0]).geometry.spaceBefore, 1);
  near(std::get<Paragraph>(lines.blocks[1]).geometry.spaceBefore, 2);
  near(std::get<Paragraph>(lines.blocks[2]).geometry.spaceBefore, 0.5);
  near(std::get<Paragraph>(lines.blocks[3]).geometry.spaceBefore, 1);
  near(std::get<Paragraph>(lines.blocks[4]).geometry.spaceBefore, 1);

  const auto invalidPage = loadBook(fixtures.write(rtf(R"(\li800 fallback)", R"(\paperw-1\margl1000\margr1000)")));

  near(std::get<Paragraph>(invalidPage.blocks[0]).geometry.leftInset, 800.0 / 8640.0);

  const auto extremes =
    loadBook(fixtures.write(rtf(R"(\li2147483647\fi-2147483648\sb2147483647\sl-2147483648 extremes)",
                                R"(\paperw2147483647\margl-2147483648\margr-2147483648)")));

  const auto &extreme = std::get<Paragraph>(extremes.blocks[0]).geometry;

  near(extreme.leftInset, 2147483647.0 / 6442450943.0);
  near(extreme.firstLineIndent, -2147483648.0 / 6442450943.0);
  near(extreme.spaceBefore, 2147483647.0 / 2147483648.0);
}

void nativeFormattingAndMetadata(Fixtures &fixtures) {
  auto source = rtf(R"(\qc plain {\b bold} {\i italic} {\ul under}\par\pard next\tab item\line last \\\{\})",
                    R"({\info{\title Reader RTF Python demonstration}{\author ttldtor}})");

  const auto document = loadBook(fixtures.write(source));

  source.assign(source.size(), 'x');
  source.clear();
  source.shrink_to_fit();
  check(document.format == BookFormat::RTF && document.title == "Reader RTF Python demonstration" &&
          document.author == "ttldtor",
        "RTF metadata and body own their text after input destruction");
  check(document.blocks.size() == 3 && blockText(document, 0) == "plain bold italic under" &&
          blockText(document, 1) == "next item" && blockText(document, 2) == "last \\{}",
        "Native controls, tabs, breaks and literal delimiters");

  const auto &first = std::get<Paragraph>(document.blocks.at(0));
  bool bold{};
  bool italic{};
  bool underline{};

  for (const auto &span : first.spans) {
    bold = bold || (span.bold && span.text.find("bold") != std::string::npos);
    italic = italic || (span.italic && span.text.find("italic") != std::string::npos);
    underline = underline || (span.underline && span.text.find("under") != std::string::npos);
  }

  check(first.alignment == Alignment::CENTER && bold && italic && underline &&
          !std::get<Paragraph>(document.blocks.at(1)).preformatted,
        "Character groups restore and ordinary hard breaks stay prose");
}

void stylesAndHeadings(Fixtures &fixtures) {
  const auto header =
    R"({\fonttbl{\f0\fnil\fcharset0 Consolas;}}{\stylesheet{\s0 Normal;}{\s1\outlinelevel0 Heading 1;}{\s2 Code;}{\s3\sbasedon1\i Derived;}})";

  const auto document = loadBook(fixtures.write(
    rtf(R"(\s1 Opening\par\s2   print(1)\line   return 1\par  print(2)\par\s0\f0 mono prose\par\s3 Child)", header)));

  check(document.contents.size() == 2 && std::get<Paragraph>(document.blocks.at(0)).heading == 1 &&
          std::get<Paragraph>(document.blocks.back()).heading == 1,
        "Outline and inherited styles generate native contents");

  for (const auto &entry : document.contents) {
    check(document.anchors.contains(entry.target) && document.anchors.at(entry.target) < document.blocks.size(),
          "RTF contents resolve to real blocks");
  }

  const auto &code = std::get<Paragraph>(document.blocks.at(1));
  const auto &second = std::get<Paragraph>(document.blocks.at(2));

  check(code.preformatted && code.codeGroup != 0 && code.codeGroup == second.codeGroup &&
          blockText(document, 1) == "  print(1)\n  return 1" && blockText(document, 2) == " print(2)",
        "Authored code region preserves whole lines and indentation");
  check(!std::get<Paragraph>(document.blocks.at(3)).preformatted, "Font alone does not request PRE");
  check(std::get<Paragraph>(document.blocks.back()).spans.front().italic,
        "Style inheritance retains authored inline properties");
}

void unicodeAndFallback(Fixtures &fixtures) {
  const auto document = loadBook(fixtures.write(rtf(R"(\uc1\u1040?\u-10179?\u-8704? {\uc0\u66}\u67?)")));

  check(blockText(document, 0) == "\xd0\x90\xf0\x9f\x98\x80 BC", "Signed UTF-16, surrogate pair and scoped uc count");
  check(blockText(loadBook(fixtures.write(rtf(R"(\uc1\u65\bin3 {x}B)"))), 0) == "AB",
        "Binary fallback is one logical token including delimiter bytes");

  const auto skippedControl = loadBook(fixtures.write(rtf(R"(\uc1\u65\b B)")));

  check(blockText(skippedControl, 0) == "AB" && !std::get<Paragraph>(skippedControl.blocks.front()).spans.back().bold,
        "Fallback control word counts once and does not change formatting");
  check(blockText(loadBook(fixtures.write(rtf(R"(\uc2\u65?{B}C)"))), 0) == "ABC",
        "Brace ends Unicode fallback before its delimiter");
  check(blockText(loadBook(fixtures.write(rtf(R"({\upr{ANSI}{\*\ud\uc0\u1040}})"))), 0) == "\xd0\x90",
        "upr selects Unicode alternative once");
  check(blockText(loadBook(fixtures.write(rtf(R"(\uc2\u65\~\\B)"))), 0) == "AB",
        "Escaped fallback symbols each count once");

  const auto unsupportedFont = R"({\fonttbl{\f0\fnil\fcharset128 Japanese;}})";

  check(blockText(loadBook(fixtures.write(rtf(R"(\f0\uc2\u65\'94\'4f\u66\'94\'4f)", unsupportedFont))), 0) == "AB",
        "Unsupported multibyte fallback is skipped before codepage decoding");
  rejects(
    [&] {
      loadBook(fixtures.write(rtf(R"(\f0\uc2\u65\'94\'4f\'94\'4f)", unsupportedFont)));
    },
    ErrorCode::UNSUPPORTED_FORMAT);
  rejects([&] {
    loadBook(fixtures.write(rtf(R"(\u-10179?)")));
  });
  rejects([&] {
    loadBook(fixtures.write(rtf(R"(\u-8704?)")));
  });
  rejects([&] {
    loadBook(fixtures.write(rtf(R"(\uc0\u-10179x)")));
  });
  rejects([&] {
    loadBook(fixtures.write(rtf(R"(\u65535?)")));
  });
  rejects([&] {
    loadBook(fixtures.write(rtf(R"(\uc-1 x)")));
  });
  rejects([&] {
    loadBook(fixtures.write(rtf(R"({\upr{one}})")));
  });
}

void legacyCodepages(Fixtures &fixtures) {
  const auto cyrillic = loadBook(fixtures.write(rtf(R"(\'cf\'f0\'e8\'e2\'e5\'f2)", R"(\ansicpg1251)")));

  check(blockText(cyrillic, 0) == "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82", "Explicit CP1251 bytes");
  check(blockText(loadBook(fixtures.write(rtf(R"(\'ef\'bb\'bf\'ff\'fe)"))), 0) ==
          "\xc3\xaf\xc2\xbb\xc2\xbf\xc3\xbf\xc3\xbe",
        "Legacy bytes resembling UTF BOMs remain data");

  const auto fonts =
    R"({\fonttbl{\f0\fnil\fcharset0 Latin;}{\f1\fnil\fcharset204 Cyrillic;}{\f2\fnil\fcharset128\cpg1252 Override;}})";

  const auto selected = loadBook(fixtures.write(rtf(R"(\f1\'cf\f0\'e9\f2\'e9)", fonts)));

  check(blockText(selected, 0) == "\xd0\x9f\xc3\xa9\xc3\xa9",
        "Active font charset and explicit font codepage override affect bytes");
  rejects(
    [&] {
      loadBook(fixtures.write(rtf(R"(\'e9)", R"(\ansicpg932)")));
    },
    ErrorCode::UNSUPPORTED_FORMAT);
  rejects([&] {
    loadBook(fixtures.write(rtf(R"(\'81)")));
  });
}

void fieldsBookmarksAndNotes(Fixtures &fixtures) {
  const auto document = loadBook(fixtures.write(rtf(R"({\*\bkmkstart target}TARGET{\*\bkmkend target}\par
{\field{\*\fldinst HYPERLINK \\l "target"}{\fldrslt jump}} 
{\field{\*\fldinst HYPERLINK "https://example.org/" \\l "target"}{\fldrslt remote}}\par
note{\super\chftn}{\footnote\pard Original {\super\chftn}footnote text.} 
end{\footnote\ftnalt\pard Endnote text.})")));

  const auto visible = allText(document);

  check(document.anchors.contains("#target") && visible.find("Original footnote text.") != std::string::npos &&
          visible.find("Endnote text.") != std::string::npos,
        "Bookmark and owning foot/endnote bodies survive");

  unsigned noteMarks{};

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (!span.link.empty()) {
          check(document.anchors.contains(span.link) && document.anchors.at(span.link) < document.blocks.size(),
                "Every RTF field/note/backlink resolves");
          noteMarks += span.link.starts_with("reader:rtf:note:");
        }

        if (span.text.find("remote") != std::string::npos) {
          check(span.link.empty(), "External HYPERLINK plus local switch remains external/inactive");
        }
      }
    }
  }

  check(noteMarks == 2 && document.anchors.contains("reader:rtf:ref:1") &&
          document.anchors.contains("reader:rtf:ref:2"),
        "One generated semantic reference per source note");

  const auto literal = loadBook(fixtures.write(rtf(
    R"({\*\bkmkstart a%20#\u1040?}target\par{\field{\*\fldinst HYPERLINK \\l "a%20#\u1040?"}{\fldrslt literal}})")));

  check(literal.anchors.contains("#a%20#\xd0\x90"), "Raw percent/hash/Unicode bookmark identity is not URI-decoded");
  rejects([&] {
    loadBook(
      fixtures.write(rtf(R"({\*\bkmkstart a%}target{\field{\*\fldinst HYPERLINK \\l "a%25"}{\fldrslt missing}})")));
  });
  rejects([&] {
    loadBook(fixtures.write(rtf(R"({\footnote outer{\footnote nested}})")));
  });
}

void quotedFieldArguments(Fixtures &fixtures) {
  const auto external = loadBook(fixtures.write(rtf(
    R"({\field{\*\fldinst HYPERLINK "https://example.invalid/" \\l "unused" \\o "tip \\"quoted\\" end "}{\fldrslt external}})")));

  check(external.blocks.size() == 1 && blockText(external, 0) == "external",
        "Escaped tooltip quotes do not hide the cached field result");

  for (const auto &span : std::get<Paragraph>(external.blocks.front()).spans) {
    check(span.link.empty(), "Escaped tooltip does not activate an external URL");
  }

  const auto local = loadBook(fixtures.write(rtf(
    R"({\*\bkmkstart target}TARGET\par{\field{\*\fldinst HYPERLINK \\l "target" \\o "tip \\"quoted\\" end "}{\fldrslt local}})")));

  check(std::get<Paragraph>(local.blocks.back()).spans.front().link == "#target",
        "Quoted tooltip preserves a local bookmark destination");

  const auto literal = loadBook(fixtures.write(
    rtf(R"({\*\bkmkstart a"b\\c}TARGET\par{\field{\*\fldinst HYPERLINK \\l "a\\"b\\\\c"}{\fldrslt literal}})")));

  check(literal.anchors.contains(R"(#a"b\c)") &&
          std::get<Paragraph>(literal.blocks.back()).spans.front().link == R"(#a"b\c)",
        "Escaped field quote/backslash resolves to the literal bookmark identity");

  rejects([&] {
    loadBook(fixtures.write(rtf(R"({\field{\*\fldinst HYPERLINK \\l "unterminated}{\fldrslt cached}})")));
  });
}

std::string authoredBookmark(std::string_view name) {
  return "{\\*\\bkmkstart " + std::string(name) + "}{\\*\\bkmkend " + std::string(name) + "}";
}

std::string exportedField(std::string_view base, std::string_view target, std::string_view label) {
  return "{\\field{\\*\\fldinst HYPERLINK \"" + std::string(base) + "\" \\\\l \"" + std::string(target) +
         "\"}{\\fldrslt " + std::string(label) + "}}";
}

std::string visibleLink(const Document &document, std::string_view label) {
  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (span.text == label) {
          return span.link;
        }
      }
    }
  }

  throw std::runtime_error("Missing original RTF field result: " + std::string(label));
}

void reciprocalExportedNotes(Fixtures &fixtures) {
  constexpr std::string_view ORIGIN = "https://example.invalid/book/read";
  const auto graph = authoredBookmark("r1") + exportedField(ORIGIN, "n1#n1", "forward") + "\\par" +
                     authoredBookmark("r2") + exportedField(ORIGIN, "n2#n2", "unpaired") + "\\par" +
                     authoredBookmark("n1") + authoredBookmark("alias") + exportedField(ORIGIN, "r1#r1", "return") +
                     "\\par" + exportedField(ORIGIN, "n1#alias", "alias") + "\\par" +
                     exportedField(ORIGIN, "n1#r1", "separate") + "\\par" +
                     exportedField("https://other.invalid/book/read", "n1#n1", "other") + "\\par" +
                     exportedField(ORIGIN, "n1", "ordinary") + "\\par" + authoredBookmark("n2") + "NOTE2\\par" +
                     authoredBookmark("n%25") + exportedField(ORIGIN, "n%25#n%25", "percent") + "\\par" +
                     authoredBookmark("literal#literal") + authoredBookmark("literal") +
                     exportedField(ORIGIN, "literal#literal", "literal-external") + "\\par" +
                     R"({\field{\*\fldinst HYPERLINK \\l "literal#literal"}{\fldrslt literal-local}})";
  auto source = rtf(graph);
  const auto document = loadBook(fixtures.write(source));

  source.assign(source.size(), 'x');
  source.clear();
  source.shrink_to_fit();
  check(visibleLink(document, "forward") == "#n1" && visibleLink(document, "return") == "#r1" &&
          visibleLink(document, "unpaired") == "#n2",
        "Reciprocal authored sections identify one exported origin, including its one-way final note");
  check(visibleLink(document, "alias") == "#alias" && visibleLink(document, "percent") == "#n%25",
        "Coincident aliases and raw percent identities remain owning local targets");
  check(visibleLink(document, "separate").empty() && visibleLink(document, "other").empty() &&
          visibleLink(document, "ordinary").empty() && visibleLink(document, "literal-external").empty() &&
          visibleLink(document, "literal-local") == "#literal#literal",
        "Distinct aliases, other origins, ordinary external targets and literal compound IDs are not rewritten");

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        check(span.link.empty() ||
                (document.anchors.contains(span.link) && document.anchors.at(span.link) < document.blocks.size()),
              "Every restored exported link resolves to a retained authored block");
      }
    }
  }

  const auto oneWay = loadBook(fixtures.write(rtf(authoredBookmark("r1") + exportedField(ORIGIN, "n1#n1", "one-way") +
                                                  "\\par" + authoredBookmark("n1") + "NOTE")));
  const auto self = loadBook(fixtures.write(rtf(authoredBookmark("n1") + exportedField(ORIGIN, "n1#n1", "self"))));
  const auto crossed = loadBook(
    fixtures.write(rtf(authoredBookmark("r1") + exportedField(ORIGIN, "n1#n1", "crossed-forward") + "\\par" +
                       authoredBookmark("n1") + exportedField("https://other.invalid/", "r1#r1", "crossed-return"))));

  check(visibleLink(oneWay, "one-way").empty() && visibleLink(self, "self").empty() &&
          visibleLink(crossed, "crossed-forward").empty() && visibleLink(crossed, "crossed-return").empty(),
        "A matching anchor, a self edge or reciprocity across different origins cannot prove local export identity");

  const auto hidden =
    loadBook(fixtures.write(rtf(authoredBookmark("r1") + "SOURCE {\\v " + exportedField(ORIGIN, "n1#n1", "hidden") +
                                "}\\par" + authoredBookmark("n1") + exportedField(ORIGIN, "r1#r1", "visible-back"))));

  check(hidden.anchors.at("#r1") != hidden.anchors.at("#n1") && visibleLink(hidden, "visible-back").empty(),
        "A hidden exported field cannot establish reciprocal origin between distinct retained blocks");

  const auto nested = loadBook(fixtures.write(
    rtf(authoredBookmark("r1") +
        exportedField(ORIGIN, "n1#n1", "outer-before" + exportedField(ORIGIN, "n2#n2", "inner") + "outer-after") +
        "\\par" + authoredBookmark("n1") + exportedField(ORIGIN, "r1#r1", "back-one") + "\\par" +
        authoredBookmark("n2") + exportedField(ORIGIN, "r1#r1", "back-two"))));

  check(visibleLink(nested, "outer-before") == "#n1" && visibleLink(nested, "outer-after") == "#n1" &&
          visibleLink(nested, "inner") == "#n2",
        "Nested exported candidate growth cannot invalidate the outer owning field link");

  constexpr std::size_t REPEATED_NOTE_LINKS = 2000;
  std::string repeated = authoredBookmark("source");

  for (std::size_t index = 0; index < REPEATED_NOTE_LINKS; ++index) {
    repeated += exportedField(ORIGIN, "note#note", "ref");
  }

  repeated += "\\par" + authoredBookmark("note") + exportedField(ORIGIN, "source#source", "back");

  const auto many = loadBook(fixtures.write(rtf(repeated)));
  std::size_t restored{};

  for (const auto &block : many.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        restored += span.link == "#note";
      }
    }
  }

  check(restored == REPEATED_NOTE_LINKS && visibleLink(many, "back") == "#source",
        "Repeated exported note edges use the same indexed reciprocal origin");

  Limits limits;
  std::size_t low{};
  std::size_t high = 4096;

  while (low + 1 < high) {
    const auto middle = low + (high - low) / 2;

    limits.maxRtfWorkEvents = middle;

    try {
      loadBook(fixtures.write(rtf(graph)), limits);
      high = middle;
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::LIMIT_EXCEEDED, "Exported graph work probe must only hit its work cap");
      low = middle;
    }
  }

  limits.maxRtfWorkEvents = high;
  check(visibleLink(loadBook(fixtures.write(rtf(graph)), limits), "forward") == "#n1",
        "Exact exported graph work admission includes resolution passes");
  --limits.maxRtfWorkEvents;
  rejects(
    [&] {
      loadBook(fixtures.write(rtf(graph)), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
}

// Encoded ownership/budget fixture; pixel decoder qualification uses real producer images.
std::string encodedPayload() {
  constexpr std::size_t PAYLOAD_BYTES = 128;
  std::string result(PAYLOAD_BYTES, '\0');
  const std::string signature("\x89PNG\r\n\x1a\n", 8);

  std::copy(signature.begin(), signature.end(), result.begin());
  result[8] = '{';
  result[9] = '}';
  result[10] = '\\';

  return result;
}

std::string hex(std::string_view bytes) {
  constexpr std::string_view DIGITS = "0123456789abcdef";
  std::string result;

  for (const unsigned char byte : bytes) {
    result += DIGITS[byte >> 4];
    result += DIGITS[byte & 15];
  }

  return result;
}

void picturesAndBudgets(Fixtures &fixtures) {
  const auto payload = encodedPayload();
  const auto source = rtf("{\\pict\\pngblip{\\*\\blipuid deadbeefdeadbeefdeadbeefdeadbeef}" + hex(payload) + "}");
  const auto document = loadBook(fixtures.write(source));

  check(document.resources.size() == 1 && document.blocks.size() == 1 &&
          std::holds_alternative<ImageBlock>(document.blocks.front()),
        "Supported RTF picture remains one native image block");

  const auto &resource = document.resources.begin()->second;

  check(resource.mediaType == "image/png" && std::string(resource.bytes.begin(), resource.bytes.end()) == payload,
        "Nested blipuid metadata is excluded from owned picture payload");

  const auto binarySource = rtf("{\\pict\\pngblip\\bin" + std::to_string(payload.size()) + " " + payload + "}");
  auto binaryInput = binarySource;
  const auto binary = loadBook(fixtures.write(binaryInput));

  binaryInput.assign(binaryInput.size(), 'x');
  binaryInput.clear();
  check(std::string(binary.resources.begin()->second.bytes.begin(), binary.resources.begin()->second.bytes.end()) ==
          payload,
        "Binary PICT braces/backslash/NUL remain exact owning bytes");

  const auto primary = loadBook(fixtures.write(rtf("{\\*\\shppict{\\pict\\pngblip " + hex(payload) +
                                                   "}}"
                                                   "{\\nonshppict{\\pict\\wmetafile8 01020304}}")));

  check(primary.resources.size() == 1 && primary.blocks.size() == 1 &&
          allText(primary).find("Unsupported") == std::string::npos,
        "Supported shppict suppresses compatibility WMF without duplicate picture or alternative");

  const auto fallback = loadBook(fixtures.write(rtf("{\\*\\shppict{\\pict\\wmetafile8 0102}}"
                                                    "{\\nonshppict{\\pict\\pngblip " +
                                                    hex(payload) + "}}")));

  check(fallback.resources.size() == 1 && fallback.blocks.size() == 1,
        "Raster compatibility picture replaces unsupported primary once");
  check(allText(loadBook(fixtures.write(rtf(R"({\pict\wmetafile8 0102})")))).find("Unsupported RTF picture") !=
          std::string::npos,
        "Unsupported vector picture has readable alternative");

  Limits limits;

  limits.maxImageBytes = payload.size();
  check(loadBook(fixtures.write(binarySource), limits).resources.size() == 1, "Exact encoded picture limit");
  limits.maxImageBytes = payload.size() - 1;
  rejects(
    [&] {
      loadBook(fixtures.write(binarySource), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxExpandedBytes = binarySource.size() + payload.size();
  check(loadBook(fixtures.write(binarySource), limits).resources.size() == 1,
        "Exact raw-source plus encoded-payload admission");
  --limits.maxExpandedBytes;
  rejects(
    [&] {
      loadBook(fixtures.write(binarySource), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects([&] {
    loadBook(fixtures.write(rtf(R"({\pict\pngblip 0})")));
  });
  rejects([&] {
    loadBook(fixtures.write(rtf(R"({\pict\pngblip gg})")));
  });
}

void hiddenDestinationsAndListMarkers(Fixtures &fixtures) {
  const auto hidden = loadBook(fixtures.write(rtf(R"({\v hidden{\pict\pngblip 00}{\*\shppict{\pict\pngblip 00}}
{\footnote invisible note}\v0 visible}\par{\deleted deleted{\pict\pngblip 00}
{\*\shppict{\pict\pngblip 00}}{\footnote invisible deleted note}\deleted0 restored})")));

  check(hidden.resources.empty() && hidden.anchors.empty() && allText(hidden) == "visible\nrestored\n",
        "Hidden/deleted images and notes have no side effects, while generic unhide restores visible text");

  const auto captured =
    loadBook(fixtures.write(rtf("body", R"({\info{\title Safe{\pict\pngblip 00}{\footnote hidden}}})")));

  check(captured.title == "Safe" && captured.resources.empty() && captured.anchors.empty(),
        "Captured metadata cannot publish pictures/notes or their payload text");

  const auto fonts = R"({\fonttbl{\f0\fnil\fcharset0 Latin;}{\f3\fnil\fcharset128 OpenSymbol;}})";
  const auto lists = loadBook(fixtures.write(rtf(R"({\listtext\pard\plain\loch\f3 \'96\tab}one\par
{\pntext\pard\plain\f3 \'96\tab}two\par{\listtext 3.\tab}three\par{\listtext\u8226?\tab}four)",
                                                 fonts)));

  check(blockText(lists, 0) == "\xe2\x80\xa2 one" && blockText(lists, 1) == "\xe2\x80\xa2 two" &&
          blockText(lists, 2) == "3. three" && blockText(lists, 3) == "\xe2\x80\xa2 four",
        "Scoped unsupported marker glyph uses one bullet; ASCII and Unicode markers survive");
  rejects(
    [&] {
      loadBook(fixtures.write(rtf(R"(\f3\'96)", fonts)));
    },
    ErrorCode::UNSUPPORTED_FORMAT);
}

void readableTables(Fixtures &fixtures) {
  const auto document =
    loadBook(fixtures.write(rtf(R"(\trowd\intbl one\cell two\cell\row\trowd\intbl three\cell four\cell\row)")));

  check(document.blocks.size() == 2 && blockText(document, 0).find("one | two") != std::string::npos &&
          blockText(document, 1).find("three | four") != std::string::npos,
        "RTF tables retain row boundaries and readable cell separators");
}

void independentWorkBudget(Fixtures &fixtures) {
  const Limits defaults;
  const auto repetitions = defaults.maxBlocks / 2 + 1;
  std::string source = R"({\rtf1 )";

  // Both parsing passes exceed the former block-derived work limit while
  // retaining only one paragraph and one indexed group.
  for (std::size_t index = 0; index < repetitions; ++index) {
    source += R"(\b0)";
  }

  source += " ok}";

  const auto book = fixtures.write(source);

  check(blockText(loadBook(book), 0) == "ok", "Large control stream fits the default independent work budget");

  Limits limits;

  limits.maxBlocks = 1;

  check(blockText(loadBook(fixtures.write(rtf(R"(\b0 ok)")), limits), 0) == "ok",
        "Stored block limit does not count parser events");

  limits.maxRtfWorkEvents = 0;

  rejects(
    [&] {
      loadBook(book, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);

  limits = {};
  limits.maxBlocks = 1;

  rejects(
    [&] {
      loadBook(fixtures.write(rtf(R"(one\par two)")), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
}

void hexEscapes() {
  using formats::decodeRtfHexByte;

  check(decodeRtfHexByte("00") == 0 && decodeRtfHexByte("fF") == 255, "RTF hex byte boundaries");
  check(decodeRtfHexByte("A9") == 0xa9, "RTF hex nibble order");

  for (const auto digits : {"", "a", "a}", "gg", "x1", "1x", "000"}) {
    rejects([&] {
      decodeRtfHexByte(digits);
    });
  }
}

void malformedAndBounds(Fixtures &fixtures) {
  for (const auto source : {"", "plain", "{\\rtf2 x}", "{\\rtf1 x", "{\\rtf1 x}}", "{\\rtf1 x} trailing",
                            "{\\rtf1 \\foo2147483648 x}", "{\\rtf1 \\foo- x}", "{\\rtf1 \\bin-1 x}",
                            "{\\rtf1 \\bin9 x}", "{\\rtf1 \\u x}", "{\\rtf1 \\deff-1 x}"}) {
    rejects([&] {
      loadBook(fixtures.write(source));
    });
  }

  check(blockText(loadBook(fixtures.write(rtf("{\\*\\unknown\\bin3 {x}}body"))), 0) == "body",
        "Ignored star destination still consumes binary braces exactly");
  check(blockText(loadBook(fixtures.write(rtf("\\" + std::string(32, 'a') + " text"))), 0) == "text",
        "Exact 32-letter control-word bound");
  rejects([&] {
    loadBook(fixtures.write(rtf("\\" + std::string(33, 'a') + " text")));
  });

  Limits limits;

  limits.maxTextParagraphBytes = 3;
  check(blockText(loadBook(fixtures.write(rtf("abc")), limits), 0) == "abc", "Exact retained paragraph fit");
  rejects(
    [&] {
      loadBook(fixtures.write(rtf("abcd")), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [&] {
      loadBook(fixtures.write(rtf("abc", R"({\info{\title abcd}})")), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};

  const auto bounded = rtf("abc");

  limits.maxExpandedBytes = bounded.size();
  check(blockText(loadBook(fixtures.write(bounded), limits), 0) == "abc", "Exact raw/model source admission");
  --limits.maxExpandedBytes;
  rejects(
    [&] {
      loadBook(fixtures.write(bounded), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxRtfWorkEvents = 4;

  const std::string simple = "{\\rtf1 x}";

  check(blockText(loadBook(fixtures.write(simple), limits), 0) == "x", "Exact lexer/semantic control work fit");
  limits.maxRtfWorkEvents = 3;
  rejects(
    [&] {
      loadBook(fixtures.write(simple), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};

  std::string deep = "{\\rtf1 " + std::string(63, '{') + "x" + std::string(63, '}') + "}";

  check(blockText(loadBook(fixtures.write(deep)), 0) == "x", "Exact root-inclusive group depth64");
  deep = "{\\rtf1 " + std::string(64, '{') + "x" + std::string(64, '}') + "}";
  rejects(
    [&] {
      loadBook(fixtures.write(deep));
    },
    ErrorCode::LIMIT_EXCEEDED);
}
} // namespace

int main() {
  try {
    Fixtures fixtures;

    paragraphMetrics(fixtures);
    nativeFormattingAndMetadata(fixtures);
    stylesAndHeadings(fixtures);
    unicodeAndFallback(fixtures);
    legacyCodepages(fixtures);
    fieldsBookmarksAndNotes(fixtures);
    quotedFieldArguments(fixtures);
    reciprocalExportedNotes(fixtures);
    picturesAndBudgets(fixtures);
    hiddenDestinationsAndListMarkers(fixtures);
    readableTables(fixtures);
    independentWorkBudget(fixtures);
    hexEscapes();
    malformedAndBounds(fixtures);
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
