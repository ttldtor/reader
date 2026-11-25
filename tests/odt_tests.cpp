// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/document.hpp"
#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>
#include <miniz.h>
#include <unordered_map>

namespace {
using namespace reader;
using Member = std::pair<std::string, std::string>;
namespace fs = std::filesystem;
constexpr std::string_view MIME_TYPE = "application/vnd.oasis.opendocument.text";

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-odt-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create ODT fixture directory");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root.parent_path() == fs::temp_directory_path() && root.filename().string().starts_with("reader-odt-tests-")) {
      fs::remove_all(root, ignored);
    }
  }

  fs::path write(const std::vector<Member> &members) {
    const auto path = root / ("book-" + std::to_string(next++) + ".odt");
    mz_zip_archive archive{};
    const auto nativePath = path.string();

    check(mz_zip_writer_init_file(&archive, nativePath.c_str(), 0), "Cannot initialize original ODT fixture");

    try {
      for (const auto &[name, content] : members) {
        check(mz_zip_writer_add_mem(&archive, name.c_str(), content.data(), content.size(), MZ_NO_COMPRESSION),
              "Cannot write ODT part");
      }

      check(mz_zip_writer_finalize_archive(&archive), "Cannot finalize ODT fixture");
    } catch (...) {
      mz_zip_writer_end(&archive);
      throw;
    }

    mz_zip_writer_end(&archive);

    return path;
  }

private:
  fs::path root;
  unsigned next{};
};

std::string xml(std::string_view kind, std::string_view children) {
  return "<o:" + std::string(kind) +
         " xmlns:o=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
         "xmlns:t=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" "
         "xmlns:s=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\" "
         "xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\" "
         "xmlns:d=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\" "
         "xmlns:x=\"http://www.w3.org/1999/xlink\" xmlns:b=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\" "
         "xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\" "
         "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
         "xmlns:m=\"urn:oasis:names:tc:opendocument:xmlns:meta:1.0\" o:version=\"1.3\">" +
         std::string(children) + "</o:" + std::string(kind) + ">";
}

std::string manifest(std::string_view extra = {}) {
  return "<m:manifest xmlns:m=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" m:version=\"1.3\">"
         "<m:file-entry m:full-path=\"/\" m:media-type=\"application/vnd.oasis.opendocument.text\"/>"
         "<m:file-entry m:full-path=\"content.xml\" m:media-type=\"text/xml\"/>" +
         std::string(extra) + "</m:manifest>";
}

std::vector<Member> package(std::string_view body, std::string_view automaticStyles = {}) {
  return {{"mimetype", std::string(MIME_TYPE)},
          {"META-INF/manifest.xml", manifest()},
          {"content.xml", xml("document-content", "<o:automatic-styles>" + std::string(automaticStyles) +
                                                    "</o:automatic-styles><o:body><o:text>" + std::string(body) +
                                                    "</o:text></o:body>")}};
}

std::string paragraph(std::string_view text, std::string_view style = {}) {
  return "<t:p" + (style.empty() ? std::string{} : " t:style-name=\"" + std::string(style) + "\"") + ">" +
         std::string(text) + "</t:p>";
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
      throw std::runtime_error("Wrong ODT error category: " + std::string(error.what()));
    }

    return;
  }

  throw std::runtime_error("Expected ODT rejection");
}

void nativeTextAndMetadata(Fixtures &fixtures) {
  auto members = package("<t:h t:outline-level=\"2\">Native <t:span t:style-name=\"Rich\">heading</t:span></t:h>"
                         "<t:p> A &amp;nbsp;<t:s t:c=\"2\"/>B<t:tab/>C<t:line-break/>next"
                         "<evil:script xmlns:evil=\"urn:foreign\"><t:span>LEAK</t:span></evil:script>"
                         "<o:scripts><t:span>SCRIPT</t:span></o:scripts></t:p>",
                         "<s:style s:name=\"Rich\" s:family=\"text\"><s:text-properties fo:font-weight=\"bold\" "
                         "fo:font-style=\"italic\" s:text-underline-style=\"solid\"/></s:style>");

  members.emplace_back("meta.xml",
                       xml("document-meta", "<o:meta><dc:title>Reader <![CDATA[Python]]> &amp;nbsp; book</dc:title>"
                                            "<dc:creator>ttldtor</dc:creator></o:meta>"));

  const auto document = loadBook(fixtures.write(members));

  for (auto &[name, bytes] : members) {
    bytes.assign(bytes.size(), 'x');
  }

  members.clear();
  members.shrink_to_fit();
  check(document.format == BookFormat::ODT && document.title == "Reader Python &nbsp; book" &&
          document.author == "ttldtor",
        "Metadata owns text/CDATA with one-time entity decoding after source destruction");
  check(document.blocks.size() == 3 && blockText(document, 0) == "Native heading" &&
          blockText(document, 1) == "A &nbsp;\xc2\xa0\xc2\xa0"
                                    "B C" &&
          blockText(document, 2) == "next",
        "Native ODT text, explicit spaces and hard breaks");

  const auto &heading = std::get<Paragraph>(document.blocks.at(0));

  check(heading.heading == 2 && heading.spans.back().bold && heading.spans.back().italic &&
          heading.spans.back().underline && !std::get<Paragraph>(document.blocks.at(1)).preformatted,
        "Native inline styles without paragraph PRE");
  check(document.contents.size() == 1 && document.anchors.at(document.contents.front().target) == 0,
        "Generated native heading contents");

  const auto aliases =
    loadBook(fixtures.write(package("<t:p xmlns:t=\"urn:foreign\">WRONG</t:p>" + paragraph("right"))));

  check(allText(aliases).find("WRONG") == std::string::npos && allText(aliases).find("right") != std::string::npos,
        "Namespace rebinding does not impersonate ODF text elements");
}

void styleInheritanceAndCode(Fixtures &fixtures) {
  auto members = package(paragraph("inherited <t:span t:style-name=\"Strong\">bold</t:span>", "P1") +
                           paragraph("  print(1)<t:tab/>tail", "Source_20_Code") +
                           paragraph("  print(2)", "Source_20_Code") + paragraph("mono prose", "Mono"),
                         "<s:style s:name=\"P1\" s:family=\"paragraph\" "
                         "s:parent-style-name=\"Derived\"><s:text-properties fo:font-weight=\"normal\"/></s:style>");

  members.emplace_back(
    "styles.xml",
    xml("document-styles",
        "<o:styles>"
        "<s:default-style s:family=\"paragraph\"><s:paragraph-properties fo:text-align=\"left\"/></s:default-style>"
        "<s:style s:name=\"Base\" s:family=\"paragraph\"><s:paragraph-properties "
        "fo:text-align=\"right\"/><s:text-properties fo:font-weight=\"bold\"/></s:style>"
        "<s:style s:name=\"Derived\" s:family=\"paragraph\" s:parent-style-name=\"Base\"><s:text-properties "
        "fo:font-style=\"italic\" s:text-underline-style=\"solid\"/></s:style>"
        "<s:style s:name=\"Strong\" s:family=\"text\"><s:text-properties fo:font-weight=\"bold\"/></s:style>"
        "<s:style s:name=\"Source_20_Code\" s:family=\"paragraph\"/>"
        "<s:style s:name=\"Mono\" s:family=\"paragraph\"><s:text-properties fo:font-family=\"monospace\"/></s:style>"
        "</o:styles><o:automatic-styles><s:style s:name=\"P1\" s:family=\"paragraph\"><s:text-properties "
        "fo:font-style=\"normal\"/></s:style></o:automatic-styles>"));

  const auto document = loadBook(fixtures.write(members));
  const auto &ordinary = std::get<Paragraph>(document.blocks.at(0));
  const auto &code = std::get<Paragraph>(document.blocks.at(1));

  check(ordinary.alignment == Alignment::RIGHT && !ordinary.spans.front().bold && ordinary.spans.front().italic &&
          ordinary.spans.front().underline && ordinary.spans.back().bold,
        "Automatic/common parent inheritance and inline override");
  check(code.preformatted && code.codeGroup != 0 &&
          code.codeGroup == std::get<Paragraph>(document.blocks.at(2)).codeGroup &&
          blockText(document, 1) == "  print(1)\ttail",
        "Encoded Source Code style preserves literal indentation/tab and contiguous region");
  check(!std::get<Paragraph>(document.blocks.at(3)).preformatted, "Monospaced font alone does not make prose PRE");

  auto cycle =
    package(paragraph("cycle", "A"), "<s:style s:name=\"A\" s:family=\"paragraph\" s:parent-style-name=\"B\"/>"
                                     "<s:style s:name=\"B\" s:family=\"paragraph\" s:parent-style-name=\"A\"/>");

  rejects([&] {
    loadBook(fixtures.write(cycle));
  });
}

void bookmarksAndNotes(Fixtures &fixtures) {
  auto members = package(
    paragraph("<t:bookmark t:name=\"target\"/>TARGET") +
    paragraph(
      "<t:a x:href=\"#target\">jump</t:a> <t:a x:href=\"https://example.org/\">remote</t:a> "
      "<t:note t:id=\"A\" t:note-class=\"footnote\"><t:note-citation>a</t:note-citation><t:note-body><t:p>NOTE_A_BODY "
      "<t:note-ref t:ref-name=\"B\"/></t:p></t:note-body></t:note> "
      "<t:note t:id=\"B\" t:note-class=\"endnote\"><t:note-citation>b</t:note-citation><t:note-body><t:p>NOTE_B_BODY "
      "<t:note-ref t:ref-name=\"A\"/></t:p></t:note-body></t:note>"));

  const auto document = loadBook(fixtures.write(members));
  const auto visible = allText(document);
  const auto once = [&](std::string_view token) {
    const auto first = visible.find(token);

    return first != std::string::npos && visible.find(token, first + token.size()) == std::string::npos;
  };

  check(once("NOTE_A_BODY") && once("NOTE_B_BODY"), "Cyclic foot/endnote graph emits each body once");

  std::unordered_map<std::string, unsigned> links;

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (!span.link.empty()) {
          check(document.anchors.contains(span.link) && document.anchors.at(span.link) < document.blocks.size(),
                "Every ODT link/reference/backlink resolves in bounds");
          ++links[span.link];
        }

        if (span.text.find("remote") != std::string::npos) {
          check(span.link.empty(), "External ODT hyperlink remains inactive");
        }
      }
    }
  }

  check(links["reader:odt:note:1"] == 2 && links["reader:odt:note:2"] == 2 && links["#target"] == 1,
        "Embedded notes and forward/late references remain interactive");
  check(links["reader:odt:ref:1:0"] == 1 && links["reader:odt:ref:1:1"] == 1 && links["reader:odt:ref:2:0"] == 1 &&
          links["reader:odt:ref:2:1"] == 1,
        "Each cyclic/late note reference has one return link");
  check(blockText(document, document.anchors.at("reader:odt:ref:1:1")).find("NOTE_B_BODY") != std::string::npos,
        "Late B-to-A reference anchors the actual B body");

  rejects([&] {
    loadBook(fixtures.write(package(paragraph("<t:bookmark t:name=\"same\"/><t:bookmark t:name=\"same\"/>x"))));
  });
  rejects([&] {
    loadBook(fixtures.write(package(paragraph("<t:a x:href=\"#absent\">missing</t:a>"))));
  });
  rejects([&] {
    loadBook(fixtures.write(package(paragraph("<t:note-ref t:ref-name=\"absent\"/>"))));
  });
  rejects([&] {
    loadBook(
      fixtures.write(package(paragraph("<t:note t:id=\"same\"><t:note-body><t:p>a</t:p></t:note-body></t:note>"
                                       "<t:note t:id=\"same\"><t:note-body><t:p>b</t:p></t:note-body></t:note>"))));
  });
}

void listsTablesAndImages(Fixtures &fixtures) {
  auto members = package(
    "<t:list "
    "t:style-name=\"L1\"><t:list-item><t:p>three</t:p></t:list-item><t:list-item><t:p>four</t:p></t:list-item></t:list>"
    "<b:table><b:table-row b:number-rows-repeated=\"2\"><b:table-cell "
    "b:number-columns-repeated=\"2\"><t:p>X</t:p></b:table-cell>"
    "<b:table-cell><t:p>Y</t:p><t:p>Z</t:p></b:table-cell></b:table-row></b:table>",
    "<t:list-style s:name=\"L1\"><t:list-level-style-number t:level=\"1\" t:start-value=\"3\" "
    "s:num-format=\"1\"/></t:list-style>");

  members.emplace_back("styles.xml",
                       xml("document-styles",
                           "<o:styles><t:list-style s:name=\"L1\">"
                           "<t:list-level-style-bullet t:level=\"1\" t:bullet-char=\"*\"/></t:list-style></o:styles>"));

  const auto document = loadBook(fixtures.write(members));

  check(blockText(document, 0) == "3. three" && blockText(document, 1) == "4. four",
        "Scoped automatic numeric list style overrides common bullet style");
  check(blockText(document, 2) == "X | X | Y / Z" && blockText(document, 3) == "X | X | Y / Z",
        "Repeated table rows/cells have readable bounded fallback");

  auto images = package(
    paragraph("before<d:frame><d:image x:href=\"Pictures/image.png\"/><svg:desc>own alt</svg:desc></d:frame>after") +
    paragraph("<d:frame><d:image x:href=\"./Pictures/image.png\"/></d:frame>"));

  const std::string bytes("\x89PNG\r\n\x1a\n", 8);

  images.emplace_back("Pictures/image.png", bytes);

  const auto imageDocument = loadBook(fixtures.write(images));

  check(imageDocument.resources.size() == 1 && imageDocument.blocks.size() == 4 &&
          blockText(imageDocument, 0) == "before" && blockText(imageDocument, 2) == "after",
        "Deferred canonical image dedup preserves adjacent body blocks");

  const auto &first = std::get<ImageBlock>(imageDocument.blocks.at(1));
  const auto &second = std::get<ImageBlock>(imageDocument.blocks.at(3));

  check(first.resource == second.resource && first.alternative == "own alt" &&
          imageDocument.resources.at(first.resource).bytes.size() == bytes.size(),
        "Owning ODT alt and encoded resource bytes");

  Limits limits;

  limits.maxImageBytes = bytes.size() - 1;
  rejects(
    [&] {
      loadBook(fixtures.write(images), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  images.pop_back();
  rejects([&] {
    loadBook(fixtures.write(images));
  });

  const auto external = loadBook(fixtures.write(package(paragraph(
    "<d:frame><d:image x:href=\"file:///never-read/image.png\"/><svg:desc>external alt</svg:desc></d:frame>"))));

  check(external.resources.empty() && allText(external).find("external alt") != std::string::npos,
        "External image becomes alt without filesystem/network fetch");
  rejects([&] {
    loadBook(fixtures.write(package(paragraph("<d:frame><d:image x:href=\"../outside.png\"/></d:frame>"))));
  });
}

void packageValidation(Fixtures &fixtures) {
  auto bad = package(paragraph("body"));

  bad.front().second = "wrong";
  rejects([&] {
    loadBook(fixtures.write(bad));
  });
  bad = package(paragraph("body"));
  bad.erase(bad.begin());
  rejects([&] {
    loadBook(fixtures.write(bad));
  });
  bad = package(paragraph("body"));
  bad.erase(bad.begin() + 1);
  rejects([&] {
    loadBook(fixtures.write(bad));
  });
  bad = package(paragraph("body"));
  bad.pop_back();
  rejects([&] {
    loadBook(fixtures.write(bad));
  });
  bad = package(paragraph("body"));
  bad[1].second =
    manifest("<m:file-entry m:full-path=\"secret.xml\" m:media-type=\"text/xml\"><m:encryption-data/></m:file-entry>");
  rejects(
    [&] {
      loadBook(fixtures.write(bad));
    },
    ErrorCode::UNSUPPORTED_DRM);
  bad[1].second = manifest("<foreign:encryption-data xmlns:foreign=\"urn:foreign\"/>");

  check(blockText(loadBook(fixtures.write(bad)), 0) == "body",
        "Foreign encryption lookalike does not impersonate manifest encryption");
  bad = package(paragraph("body"));
  bad.emplace_back("meta.xml",
                   xml("document-meta", "<o:meta><m:initial-creator>original author</m:initial-creator></o:meta>"));

  check(loadBook(fixtures.write(bad)).author == "original author", "Initial creator is a metadata fallback");
  bad.back().second = "<document-meta xmlns=\"urn:foreign\"/>";
  rejects([&] {
    loadBook(fixtures.write(bad));
  });
}

void textAndDepthBounds(Fixtures &fixtures) {
  Limits limits;

  limits.maxTextParagraphBytes = 8;
  check(blockText(loadBook(fixtures.write(package(paragraph("A<t:s t:c=\"3\"/>B"))), limits), 0) ==
          "A\xc2\xa0\xc2\xa0\xc2\xa0"
          "B",
        "Exact UTF-8 explicit-space byte fit");
  limits.maxTextParagraphBytes = 7;
  rejects(
    [&] {
      loadBook(fixtures.write(package(paragraph("A<t:s t:c=\"3\"/>B"))), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};

  check(blockText(loadBook(fixtures.write(package(paragraph("a<t:s t:c=\"0\"/>b")))), 0) == "ab",
        "ODF nonNegativeInteger zero is a no-op");
  check(blockText(loadBook(fixtures.write(package(paragraph("a<t:s/>b")))), 0) == "a\xc2\xa0"
                                                                                  "b",
        "Missing ODF space count defaults to one");
  rejects([&] {
    loadBook(fixtures.write(package(paragraph("<t:s t:c=\"-1\"/>"))));
  });
  rejects([&] {
    loadBook(fixtures.write(package(paragraph("<t:s t:c=\"bad\"/>"))));
  });
  rejects(
    [&] {
      loadBook(fixtures.write(package(paragraph("<t:s t:c=\"18446744073709551615\"/>"))));
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [&] {
      loadBook(fixtures.write(package(paragraph("<t:s t:c=\"000000000000000000000000000000000000000\"/>"))));
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxExpandedBytes = 20;
  rejects(
    [&] {
      loadBook(fixtures.write(package(paragraph("body"))), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxTextParagraphBytes = 5;

  auto metadata = package(paragraph("body"));

  metadata.emplace_back("meta.xml", xml("document-meta", "<o:meta><dc:title>123456</dc:title></o:meta>"));
  rejects(
    [&] {
      loadBook(fixtures.write(metadata), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};

  std::string deep;

  for (unsigned index = 0; index < 260; ++index) {
    deep += "<t:section>";
  }

  deep += paragraph("deep");

  for (unsigned index = 0; index < 260; ++index) {
    deep += "</t:section>";
  }

  rejects(
    [&] {
      loadBook(fixtures.write(package(deep)));
    },
    ErrorCode::LIMIT_EXCEEDED);
}

void repeatedWorkBounds(Fixtures &fixtures) {
  Limits limits;

  limits.maxBlocks = 4;
  check(blockText(loadBook(fixtures.write(package(paragraph("x"))), limits), 0) == "x",
        "Exact ordinary paragraph visit budget");
  limits.maxBlocks = 3;
  rejects(
    [&] {
      loadBook(fixtures.write(package(paragraph("x"))), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxBlocks = 1000;

  std::string ignored;

  for (unsigned index = 0; index < 500; ++index) {
    ignored += "<foreign:ignored xmlns:foreign=\"urn:foreign\"/>";
  }

  const auto repeatedRows =
    package("<b:table><b:table-row b:number-rows-repeated=\"500\">" + ignored + "</b:table-row></b:table>");
  const auto repeatedCells = package("<b:table><b:table-row><b:table-cell b:number-columns-repeated=\"500\">" +
                                     ignored + "</b:table-cell></b:table-row></b:table>");
  const auto repeatedParagraphs = package("<b:table><b:table-row><b:table-cell b:number-columns-repeated=\"500\">" +
                                          paragraph(ignored) + "</b:table-cell></b:table-row></b:table>");
  const auto repeatedNestedTables =
    package("<b:table><b:table-row b:number-rows-repeated=\"500\"><b:table-cell><b:table>"
            "<b:table-row b:number-rows-repeated=\"500\"><b:table-cell><t:p>x</t:p></b:table-cell></b:table-row>"
            "</b:table></b:table-cell></b:table-row></b:table>");

  const auto repeatedAlternative =
    package("<b:table><b:table-row><b:table-cell b:number-columns-repeated=\"8\"><t:p><d:frame><svg:desc>" + ignored +
            "</svg:desc><d:image "
            "x:href=\"https://example.org/image.png\"/></d:frame></t:p></b:table-cell></b:table-row></b:table>");

  rejects(
    [&] {
      loadBook(fixtures.write(repeatedAlternative), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);

  // Ignored children consumed no work in the original adapter. All three
  // repeated-owner levels must reject before quadratic rescanning, not time out.
  rejects(
    [&] {
      loadBook(fixtures.write(repeatedRows), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [&] {
      loadBook(fixtures.write(repeatedCells), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [&] {
      loadBook(fixtures.write(repeatedParagraphs), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [&] {
      loadBook(fixtures.write(repeatedNestedTables), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
}

void repeatedByteWorkBounds(Fixtures &fixtures) {
  constexpr std::size_t BYTE_WORK_LIMIT = 1024 * 1024;
  constexpr std::size_t ATTRIBUTE_BYTES = 64 * 1024;
  constexpr unsigned REPEATED_CELLS = 256;
  Limits limits;

  limits.maxExpandedBytes = BYTE_WORK_LIMIT;

  const auto repeat = std::to_string(REPEATED_CELLS);
  const auto giantStyle =
    package("<b:table><b:table-row><b:table-cell b:number-columns-repeated=\"" + repeat + "\"><t:p t:style-name=\"" +
            std::string(ATTRIBUTE_BYTES, 'x') + "\"/></b:table-cell></b:table-row></b:table>");
  const auto giantForeignName =
    package("<b:table><b:table-row><b:table-cell b:number-columns-repeated=\"" + repeat +
            "\"><t:p xmlns:foreign=\"urn:foreign\" foreign:" + std::string(ATTRIBUTE_BYTES, 'z') +
            "=\"\"/></b:table-cell></b:table-row></b:table>");

  // Few nodes and small output fit the visit/output caps. Repeated hashing
  // and namespace/name scans must independently consume their source bytes.
  rejects(
    [&] {
      loadBook(fixtures.write(giantStyle), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [&] {
      loadBook(fixtures.write(giantForeignName), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
}
} // namespace

int main() {
  try {
    Fixtures fixtures;

    nativeTextAndMetadata(fixtures);
    styleInheritanceAndCode(fixtures);
    bookmarksAndNotes(fixtures);
    listsTablesAndImages(fixtures);
    packageValidation(fixtures);
    textAndDepthBounds(fixtures);
    repeatedWorkBounds(fixtures);
    repeatedByteWorkBounds(fixtures);
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
