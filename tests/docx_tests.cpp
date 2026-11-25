// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/document.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <miniz.h>
#include <unordered_map>

namespace {
using namespace reader;
using Member = std::pair<std::string, std::string>;
namespace fs = std::filesystem;
constexpr std::string_view WORD = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
constexpr std::string_view STRICT_WORD = "http://purl.oclc.org/ooxml/wordprocessingml/main";
constexpr std::string_view REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
constexpr std::string_view STRICT_REL = "http://purl.oclc.org/ooxml/officeDocument/relationships";

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-docx-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create DOCX fixture directory");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root.parent_path() == fs::temp_directory_path() && root.filename().string().starts_with("reader-docx-tests-")) {
      fs::remove_all(root, ignored);
    }
  }

  fs::path write(const std::vector<Member> &members) {
    const auto path = root / ("book-" + std::to_string(next++) + ".docx");
    mz_zip_archive archive{};
    const auto nativePath = path.string();

    check(mz_zip_writer_init_file(&archive, nativePath.c_str(), 0), "Cannot initialize original DOCX fixture");

    try {
      for (const auto &[name, content] : members) {
        check(mz_zip_writer_add_mem(&archive, name.c_str(), content.data(), content.size(), MZ_NO_COMPRESSION),
              "Cannot write DOCX part");
      }

      check(mz_zip_writer_finalize_archive(&archive), "Cannot finalize DOCX fixture");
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

std::string relationship(std::string_view id, std::string_view type, std::string_view target, bool external = false,
                         bool strict = false) {
  return "<Relationship Id=\"" + std::string(id) + "\" Type=\"" + std::string(strict ? STRICT_REL : REL) + "/" +
         std::string(type) + "\" Target=\"" + std::string(target) + "\"" +
         (external ? " TargetMode=\"External\"" : "") + "/>";
}

std::string relationships(std::string_view content) {
  return "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">" +
         std::string(content) + "</Relationships>";
}

std::string xml(std::string_view name, std::string_view content, bool strict = false) {
  return "<w:" + std::string(name) + " xmlns:w=\"" + std::string(strict ? STRICT_WORD : WORD) + "\" xmlns:r=\"" +
         std::string(strict ? STRICT_REL : REL) +
         "\" xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
         "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
         "xmlns:v=\"urn:schemas-microsoft-com:vml\" "
         "xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\">" +
         std::string(content) + "</w:" + std::string(name) + ">";
}

std::vector<Member> package(std::string_view body, std::string_view rels = {}, bool strict = false) {
  return {
    {"[Content_Types].xml",
     "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Override "
     "PartName=\"/parts/main.xml\" "
     "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/></Types>"},
    {"_rels/.rels", relationships(relationship("main", "officeDocument", "/parts/main.xml", false, strict))},
    {"parts/main.xml", xml("document", "<w:body>" + std::string(body) + "</w:body>", strict)},
    {"parts/_rels/main.xml.rels", relationships(rels)}};
}

std::string paragraph(std::string_view text, std::string_view properties = {}) {
  return "<w:p>" + std::string(properties) + "<w:r><w:t>" + std::string(text) + "</w:t></w:r></w:p>";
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
    check(error.code == expected, "Wrong DOCX error category");

    return;
  }

  throw std::runtime_error("Expected DOCX rejection");
}

void nativeText(Fixtures &fixtures) {
  auto members = package("<w:p><w:pPr><w:jc w:val=\"center\"/></w:pPr>"
                         "<w:r><w:t>Hello &amp;nbsp; </w:t></w:r><w:r><w:rPr><w:b/><w:i/><w:u "
                         "w:val=\"single\"/></w:rPr><w:t>world</w:t></w:r>"
                         "<w:r><w:tab/><w:t>after</w:t><w:br/><w:t>next</w:t></w:r>"
                         "<w:del><w:r><w:delText>DELETED</w:delText></w:r></w:del>"
                         "<w:r><w:instrText>INSTRUCTION</w:instrText></w:r>"
                         "<w:fldSimple w:instr=\"REF ignored\"><w:r><w:t> visible result</w:t></w:r></w:fldSimple>"
                         "<w:object><w:r><w:t>OLE</w:t></w:r></w:object></w:p>");

  const auto document = loadBook(fixtures.write(members));

  check(document.format == BookFormat::DOCX && document.blocks.size() == 2, "Native DOCX and explicit break");
  check(blockText(document, 0) == "Hello &nbsp; world after" && blockText(document, 1) == "next visible result",
        "Owning run text/entity-once and visible field result");

  const auto &first = std::get<Paragraph>(document.blocks.front());

  check(first.alignment == Alignment::CENTER && !first.preformatted, "Ordinary DOCX alignment");

  bool rich{};

  for (const auto &span : first.spans) {
    rich = rich || (span.text.find("world") != std::string::npos && span.bold && span.italic && span.underline);
  }

  check(rich, "Native run properties");
}

void stylesAndCode(Fixtures &fixtures) {
  auto members = package(paragraph("Heading", "<w:pPr><w:pStyle w:val=\"Derived\"/></w:pPr>") +
                           "<w:p><w:pPr><w:pStyle w:val=\"Derived\"/><w:outlineLvl w:val=\"9\"/></w:pPr>"
                           "<w:r><w:rPr><w:rStyle w:val=\"Toggle\"/></w:rPr><w:t>toggle</w:t></w:r>"
                           "<w:r><w:rPr><w:b w:val=\"0\"/></w:rPr><w:t> direct</w:t></w:r></w:p>" +
                           paragraph("  int x = 1;", "<w:pPr><w:pStyle w:val=\"Code\"/></w:pPr>") +
                           paragraph("  return x;", "<w:pPr><w:pStyle w:val=\"Code\"/></w:pPr>") +
                           "<w:p><w:r><w:rPr><w:rFonts w:ascii=\"Consolas\"/></w:rPr><w:t>font only</w:t></w:r></w:p>",
                         relationship("styles", "styles", "styles.xml"));
  members.emplace_back(
    "parts/styles.xml",
    xml("styles",
        "<w:style w:type=\"paragraph\" w:styleId=\"Base\"><w:pPr><w:outlineLvl w:val=\"1\"/><w:jc "
        "w:val=\"right\"/></w:pPr><w:rPr><w:b/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Derived\"><w:basedOn w:val=\"Base\"/><w:rPr><w:i/></w:rPr></w:style>"
        "<w:style w:type=\"character\" w:styleId=\"Toggle\"><w:rPr><w:b/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Code\"><w:name w:val=\"Source Code\"/></w:style>"));

  const auto document = loadBook(fixtures.write(members));
  const auto &heading = std::get<Paragraph>(document.blocks.at(0));
  const auto &toggle = std::get<Paragraph>(document.blocks.at(1));
  const auto &code = std::get<Paragraph>(document.blocks.at(2));
  const auto &nextCode = std::get<Paragraph>(document.blocks.at(3));

  check(heading.heading == 2 && heading.alignment == Alignment::RIGHT && heading.spans.front().bold &&
          heading.spans.front().italic,
        "Inherited paragraph/run style and outline");
  check(!toggle.spans.front().bold && toggle.spans.front().italic && !toggle.spans.back().bold,
        "Style toggle and direct off semantics");
  check(document.contents.size() == 1 && document.anchors.contains(document.contents.front().target),
        "Native heading contents");
  check(code.preformatted && code.codeGroup != 0 && code.codeGroup == nextCode.codeGroup &&
          blockText(document, 2) == "  int x = 1;",
        "Explicit authored code style preserves indentation and contiguous region");
  check(!std::get<Paragraph>(document.blocks.at(4)).preformatted, "Font alone is not a code region");
}

void navigationAndNotes(Fixtures &fixtures) {
  auto members =
    package("<w:p><w:bookmarkStart w:id=\"0\" w:name=\"target\"/><w:r><w:t>Target</w:t></w:r></w:p>"
            "<w:p><w:hyperlink w:anchor=\"target\"><w:r><w:t>jump</w:t></w:r></w:hyperlink>"
            "<w:hyperlink r:id=\"remote\"><w:r><w:t>remote</w:t></w:r></w:hyperlink>"
            "<w:r><w:footnoteReference w:id=\"7\"/><w:footnoteReference w:id=\"7\"/><w:endnoteReference "
            "w:id=\"2\"/></w:r></w:p>",
            relationship("remote", "hyperlink", "https://example.org/", true) +
              relationship("notes", "footnotes", "notes.xml") + relationship("end", "endnotes", "ends.xml"));
  members.emplace_back("parts/notes.xml",
                       xml("footnotes", "<w:footnote w:id=\"-1\" w:type=\"separator\"><w:p/></w:footnote>"
                                        "<w:footnote w:id=\"7\">" +
                                          paragraph("Footnote") + "</w:footnote><w:footnote w:id=\"8\">" +
                                          paragraph("UNREFERENCED") + "</w:footnote>"));
  members.emplace_back("parts/ends.xml",
                       xml("endnotes", "<w:endnote w:id=\"2\">" + paragraph("Endnote") + "</w:endnote>"));

  const auto document = loadBook(fixtures.write(members));
  const auto combined = allText(document);

  check(document.anchors.contains("#target") && combined.find("Footnote") != std::string::npos &&
          combined.find("Endnote") != std::string::npos && combined.find("UNREFERENCED") == std::string::npos,
        "Referenced notes only");

  unsigned links{};

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (!span.link.empty()) {
          check(document.anchors.contains(span.link) && document.anchors.at(span.link) < document.blocks.size(),
                "Every bookmark/note/backlink resolves");
          ++links;
        }

        if (span.text.find("remote") != std::string::npos) {
          check(span.link.empty(), "External links remain inactive");
        }
      }
    }
  }

  check(links >= 6 && document.anchors.contains("reader:docx:ref:f:7:0") &&
          document.anchors.contains("reader:docx:ref:f:7:1") && document.anchors.contains("reader:docx:ref:e:2:0"),
        "Bookmark and every reference identity survive adjacent span merging");
}

void coreMetadata(Fixtures &fixtures) {
  auto members = package(paragraph("Metadata body"));

  members[1].second = relationships(relationship("main", "officeDocument", "/parts/main.xml") +
                                    "<Relationship Id=\"metadata\" "
                                    "Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/"
                                    "core-properties\" Target=\"/docProps/core.xml\"/>");
  members[0].second.insert(members[0].second.find("</Types>"),
                           "<Override PartName=\"/docProps/core.xml\" "
                           "ContentType=\"application/vnd.openxmlformats-package.core-properties+xml\"/>");
  members.emplace_back(
    "docProps/core.xml",
    "<meta:coreProperties xmlns:meta=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
    "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:wrong=\"urn:foreign\">"
    "<wrong:title>WRONG</wrong:title><dc:title>Reader C++ &amp;nbsp; "
    "title</dc:title><dc:creator>ttldtor</dc:creator></meta:coreProperties>");

  const auto document = loadBook(fixtures.write(members));

  for (auto &[name, content] : members) {
    content.assign(content.size(), 'x');
  }

  members.clear();
  members.shrink_to_fit();
  check(document.title == "Reader C++ &nbsp; title" && document.author == "ttldtor" &&
          blockText(document, 0) == "Metadata body",
        "Namespace-matched decoded core title/creator remain owning after original input is freed");

  const auto without = loadBook(fixtures.write(package(paragraph("No optional core metadata"))));

  check(!without.title.empty() && without.author.empty() && blockText(without, 0) == "No optional core metadata",
        "Missing optional core-properties relationship retains body and normal filename fallback");

  auto wrongRelation = package(paragraph("Wrong relation is ignored"));

  wrongRelation[1].second = relationships(relationship("main", "officeDocument", "/parts/main.xml") +
                                          relationship("not-core", "metadata/core-properties", "missing.xml"));

  const auto ignoredRelation = loadBook(fixtures.write(wrongRelation));

  check(ignoredRelation.author.empty() && blockText(ignoredRelation, 0) == "Wrong relation is ignored",
        "Core properties match the exact OPC package relation rather than officeDocument metadata lookalikes");

  auto invalid = package(paragraph("body"));

  invalid[1].second = relationships(relationship("main", "officeDocument", "/parts/main.xml") +
                                    "<Relationship Id=\"metadata\" "
                                    "Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/"
                                    "core-properties\" Target=\"docProps/missing.xml\"/>");
  rejects([&] {
    loadBook(fixtures.write(invalid));
  });
  invalid[1].second =
    relationships(relationship("main", "officeDocument", "/parts/main.xml") +
                  "<Relationship Id=\"metadata\" "
                  "Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" "
                  "Target=\"https://example.org/core.xml\" TargetMode=\"External\"/>");
  rejects([&] {
    loadBook(fixtures.write(invalid));
  });
  invalid[1].second = relationships(relationship("main", "officeDocument", "/parts/main.xml") +
                                    "<Relationship Id=\"metadata\" "
                                    "Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/"
                                    "core-properties\" Target=\"docProps/core.xml\"/>");
  invalid.emplace_back("docProps/core.xml", "<coreProperties xmlns=\"urn:foreign\"/>");
  rejects([&] {
    loadBook(fixtures.write(invalid));
  });
  invalid.back().second =
    "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
    "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>abcde</dc:title></cp:coreProperties>";

  Limits limits;

  limits.maxTextParagraphBytes = 5;
  check(loadBook(fixtures.write(invalid), limits).title == "abcde", "Exact metadata text bound");
  invalid.back().second =
    "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
    "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>abcdef</dc:title></cp:coreProperties>";
  rejects(
    [&] {
      loadBook(fixtures.write(invalid), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
}

void cyclicNotesAndLateReferences(Fixtures &fixtures) {
  auto members = package("<w:p><w:r><w:t>ROOT_BODY</w:t><w:footnoteReference w:id=\"1\"/></w:r></w:p>",
                         relationship("notes", "footnotes", "notes.xml"));

  members.emplace_back("parts/notes.xml",
                       xml("footnotes", "<w:footnote w:id=\"1\"><w:p><w:r><w:t>NOTE_A_BODY</w:t><w:footnoteReference "
                                        "w:id=\"2\"/></w:r></w:p></w:footnote>"
                                        "<w:footnote w:id=\"2\"><w:p><w:r><w:t>NOTE_B_BODY</w:t><w:footnoteReference "
                                        "w:id=\"1\"/></w:r></w:p></w:footnote>"));

  const auto document = loadBook(fixtures.write(members));
  const auto visible = allText(document);
  const auto occurrences = [&](std::string_view token) {
    std::size_t count{};
    std::size_t offset{};

    while ((offset = visible.find(token, offset)) != std::string::npos) {
      ++count;
      offset += token.size();
    }

    return count;
  };

  check(occurrences("NOTE_A_BODY") == 1 && occurrences("NOTE_B_BODY") == 1,
        "Cyclic A-to-B-to-A note graph emits each owning body exactly once");

  for (const auto target : {"reader:docx:note:f:1", "reader:docx:note:f:2", "reader:docx:ref:f:1:0",
                            "reader:docx:ref:f:2:0", "reader:docx:ref:f:1:1"}) {
    check(document.anchors.contains(target) && document.anchors.at(target) < document.blocks.size(),
          "Every cyclic note and reference identity names a real block");
  }

  check(blockText(document, document.anchors.at("reader:docx:ref:f:1:1")).find("NOTE_B_BODY") != std::string::npos,
        "Late B-to-A reference anchor belongs to the emitted B body");

  std::unordered_map<std::string, std::size_t> linkCounts;

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (!span.link.empty()) {
          check(document.anchors.contains(span.link) && document.anchors.at(span.link) < document.blocks.size(),
                "Every cyclic forward link and backlink resolves in bounds");
          ++linkCounts[span.link];
        }
      }
    }
  }

  check(linkCounts["reader:docx:note:f:1"] == 2 && linkCounts["reader:docx:note:f:2"] == 1,
        "Cyclic note links include the late-created B-to-A reference");
  check(linkCounts["reader:docx:ref:f:1:0"] == 1 && linkCounts["reader:docx:ref:f:2:0"] == 1 &&
          linkCounts["reader:docx:ref:f:1:1"] == 1,
        "Every cyclic reference receives one backlink, including the late-created reference");
}

void listsTablesAndStrict(Fixtures &fixtures) {
  auto members = package(
    paragraph("three", "<w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"4\"/></w:numPr></w:pPr>") +
      paragraph("four", "<w:pPr><w:numPr><w:numId w:val=\"4\"/></w:numPr></w:pPr>") + "<w:tbl><w:tr><w:tc>" +
      paragraph("cell A") + "</w:tc><w:tc>" + paragraph("cell B") + paragraph("next") + "</w:tc></w:tr></w:tbl>",
    relationship("numbers", "numbering", "numbering.xml", false, true), true);
  members.emplace_back("parts/numbering.xml", xml("numbering",
                                                  "<w:abstractNum w:abstractNumId=\"1\"><w:lvl w:ilvl=\"0\"><w:start "
                                                  "w:val=\"3\"/><w:numFmt w:val=\"decimal\"/></w:lvl></w:abstractNum>"
                                                  "<w:num w:numId=\"4\"><w:abstractNumId w:val=\"1\"/></w:num>",
                                                  true));

  const auto document = loadBook(fixtures.write(members));

  check(blockText(document, 0) == "3. three" && blockText(document, 1) == "4. four", "Strict namespace list numbering");
  check(blockText(document, 2) == "cell A | cell B / next", "Readable native table row/cell paragraphs");

  const auto rebinding = loadBook(
    fixtures.write(package("<w:p xmlns:w=\"urn:foreign\"><w:r><w:t>WRONG</w:t></w:r></w:p>" + paragraph("right"))));

  check(allText(rebinding).find("WRONG") == std::string::npos && allText(rebinding).find("right") != std::string::npos,
        "Elements match resolved namespace URI rather than local prefix");
}

void packageRoutingAndFallbacks(Fixtures &fixtures) {
  auto custom = package(paragraph("Custom default extension"));

  custom[0].second =
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"body\" "
    "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/><Default "
    "Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/></Types>";
  custom[1].second = relationships(relationship("main", "officeDocument", "/parts/main.body"));
  custom[2].first = "parts/main.body";
  custom[3].first = "parts/_rels/main.body.rels";

  check(blockText(loadBook(fixtures.write(custom)), 0) == "Custom default extension",
        "OPC discovery uses actual main part and its content-type extension");

  const auto fallback = loadBook(fixtures.write(
    package("<x:script xmlns:x=\"urn:foreign\"><w:p><w:r><w:t>BLOCKLEAK</w:t></w:r></w:p></x:script>"
            "<w:p><x:script xmlns:x=\"urn:foreign\"><w:t>INLINELEAK</w:t></x:script><w:r><w:t>safe</w:t></w:r></w:p>"
            "<mc:AlternateContent><mc:Choice Requires=\"v\"><w:p><w:r><w:t>CHOICE</w:t></w:r></w:p></mc:Choice>"
            "<mc:Fallback><w:p><w:r><w:t>FALLBACK</w:t></w:r></w:p></mc:Fallback></mc:AlternateContent>"
            "<w:p><w:r><w:fldChar w:fldCharType=\"begin\"/><w:instrText>INSTRUCTION</w:instrText><w:t>HIDDEN</w:t>"
            "<w:fldChar w:fldCharType=\"separate\"/><w:t>visible complex</w:t><w:fldChar "
            "w:fldCharType=\"end\"/></w:r></w:p>")));

  const auto visible = allText(fallback);

  check(visible.find("LEAK") == std::string::npos && visible.find("CHOICE") == std::string::npos &&
          visible.find("HIDDEN") == std::string::npos && visible.find("INSTRUCTION") == std::string::npos &&
          visible.find("FALLBACK") != std::string::npos && visible.find("visible complex") != std::string::npos,
        "Foreign script containers are skipped, one MCE branch and cached field result are retained");

  const auto emptyBookmark = loadBook(
    fixtures.write(package("<w:p><w:hyperlink w:anchor=\"empty\"><w:r><w:t>jump</w:t></w:r></w:hyperlink></w:p>"
                           "<w:p><w:bookmarkStart w:id=\"0\" w:name=\"empty\"/></w:p>")));

  check(emptyBookmark.anchors.at("#empty") < emptyBookmark.blocks.size(),
        "An empty final bookmark has a real owning block");
}

void images(Fixtures &fixtures) {
  const std::string png("\x89PNG\r\n\x1a\n", 8);
  auto members =
    package("<w:p><w:r><w:t>before</w:t><w:drawing><wp:inline><wp:docPr id=\"1\" descr=\"own alt\"/>"
            "<a:graphic><a:blip r:embed=\"image\"/></a:graphic></wp:inline></w:drawing><w:t>after</w:t></w:r></w:p>"
            "<w:p><w:r><w:pict><v:shape><v:imagedata r:id=\"image\"/></v:shape></w:pict></w:r></w:p>",
            relationship("image", "image", "media/picture.png"));
  members.emplace_back("parts/media/picture.png", png);

  const auto document = loadBook(fixtures.write(members));

  check(document.resources.size() == 1 && document.blocks.size() == 4,
        "DrawingML and VML share one deferred image resource");
  check(blockText(document, 0) == "before" && blockText(document, 2) == "after", "Image split retains adjacent prose");

  const auto &image = std::get<ImageBlock>(document.blocks.at(1));
  const auto &vml = std::get<ImageBlock>(document.blocks.at(3));

  check(image.alternative == "own alt" && image.resource == vml.resource &&
          document.resources.at(image.resource).bytes.size() == png.size(),
        "Owned alt and encoded payload after XML owner destruction");

  Limits limits;

  limits.maxImageBytes = png.size() - 1;
  rejects(
    [&] {
      loadBook(fixtures.write(members), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);

  auto external = package("<w:p><w:r><w:drawing><wp:inline><wp:docPr descr=\"external alt\"/><a:blip "
                          "r:embed=\"outside\"/></wp:inline></w:drawing></w:r></w:p>",
                          relationship("outside", "image", "file:///unread/image.png", true));

  const auto inactive = loadBook(fixtures.write(external));

  check(inactive.resources.empty() && allText(inactive).find("external alt") != std::string::npos,
        "External image never reads filesystem/network");
}

void rejectionCases(Fixtures &fixtures) {
  auto missingRoot = package(paragraph("x"));

  missingRoot.erase(missingRoot.begin() + 1);
  rejects([&] {
    loadBook(fixtures.write(missingRoot));
  });

  auto wrongType = package(paragraph("x"));

  wrongType.front().second =
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Override "
    "PartName=\"/parts/main.xml\" ContentType=\"application/vnd.ms-word.document.macroEnabled.main+xml\"/></Types>";
  rejects([&] {
    loadBook(fixtures.write(wrongType));
  });

  auto missingBody = package(paragraph("x"));

  missingBody.at(2).second = xml("document", "<w:notBody/>");
  rejects([&] {
    loadBook(fixtures.write(missingBody));
  });
  rejects([&] {
    loadBook(fixtures.write(
      package("<w:p><w:hyperlink w:anchor=\"absent\"><w:r><w:t>missing</w:t></w:r></w:hyperlink></w:p>")));
  });
  rejects([&] {
    loadBook(fixtures.write(package("<w:p><w:r><w:footnoteReference w:id=\"1\"/></w:r></w:p>")));
  });
  rejects([&] {
    loadBook(fixtures.write(package("<w:p><w:r><w:drawing><a:blip r:embed=\"absent\"/></w:drawing></w:r></w:p>")));
  });

  auto cycle = package(paragraph("cycle", "<w:pPr><w:pStyle w:val=\"A\"/></w:pPr>"),
                       relationship("styles", "styles", "styles.xml"));

  cycle.emplace_back("parts/styles.xml",
                     xml("styles", "<w:style w:type=\"paragraph\" w:styleId=\"A\"><w:basedOn w:val=\"B\"/></w:style>"
                                   "<w:style w:type=\"paragraph\" w:styleId=\"B\"><w:basedOn w:val=\"A\"/></w:style>"));
  rejects([&] {
    loadBook(fixtures.write(cycle));
  });

  auto escaped = package(paragraph("escape"), relationship("styles", "styles", "../../outside.xml"));

  rejects([&] {
    loadBook(fixtures.write(escaped));
  });
}

void bounds(Fixtures &fixtures) {
  Limits limits;

  limits.maxTextParagraphBytes = 5;
  check(blockText(loadBook(fixtures.write(package(paragraph("abcde"))), limits), 0) == "abcde",
        "Exact DOCX paragraph fit");
  rejects(
    [&] {
      loadBook(fixtures.write(package(paragraph("abcdef"))), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxExpandedBytes = 16;
  rejects(
    [&] {
      loadBook(fixtures.write(package(paragraph("text"))), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxBlocks = 8;

  std::string many;

  for (unsigned index = 0; index < 9; ++index) {
    many += paragraph("x");
  }

  rejects(
    [&] {
      loadBook(fixtures.write(package(many)), limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};

  std::string deep;

  for (unsigned index = 0; index < 260; ++index) {
    deep += "<w:sdt><w:sdtContent>";
  }

  deep += paragraph("deep");

  for (unsigned index = 0; index < 260; ++index) {
    deep += "</w:sdtContent></w:sdt>";
  }

  rejects(
    [&] {
      loadBook(fixtures.write(package(deep)));
    },
    ErrorCode::LIMIT_EXCEEDED);
}
} // namespace

int main() {
  try {
    Fixtures fixtures;

    nativeText(fixtures);
    stylesAndCode(fixtures);
    navigationAndNotes(fixtures);
    cyclicNotesAndLateReferences(fixtures);
    coreMetadata(fixtures);
    listsTablesAndStrict(fixtures);
    packageRoutingAndFallbacks(fixtures);
    images(fixtures);
    rejectionCases(fixtures);
    bounds(fixtures);
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
