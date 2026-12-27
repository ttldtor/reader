// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"
#include <iostream>
#include <miniz.h>
#include <stdexcept>

namespace {
using namespace reader;
using namespace reader::formats;
using Member = std::pair<std::string, std::string>;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

std::span<const std::uint8_t> bytes(std::string_view text) {
  return {reinterpret_cast<const std::uint8_t *>(text.data()), text.size()};
}

const Paragraph &paragraph(const Document &document, std::string_view expected) {
  for (const auto &block : document.blocks) {
    if (const auto *value = std::get_if<Paragraph>(&block)) {
      std::string text;
      for (const auto &span : value->spans)
        text += span.text;
      if (text == expected)
        return *value;
    }
  }
  throw std::runtime_error("Missing original paragraph: " + std::string(expected));
}

Bytes archive(const std::vector<Member> &members) {
  mz_zip_archive writer{};
  check(mz_zip_writer_init_heap(&writer, 0, 0), "Cannot initialize fixture ZIP");
  void *data{};
  try {
    for (const auto &[name, content] : members) {
      check(mz_zip_writer_add_mem(&writer, name.c_str(), content.data(), content.size(), MZ_NO_COMPRESSION),
            "Cannot write fixture member");
    }
    std::size_t size{};
    check(mz_zip_writer_finalize_heap_archive(&writer, &data, &size), "Cannot finalize fixture ZIP");
    const auto *begin = static_cast<const std::uint8_t *>(data);
    Bytes result(begin, begin + size);
    mz_free(data);
    mz_zip_writer_end(&writer);
    return result;
  } catch (...) {
    mz_free(data);
    mz_zip_writer_end(&writer);
    throw;
  }
}

void fb2Semantics() {
  constexpr std::string_view SOURCE = R"(<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">
<description><title-info><book-title>Semantic fixture</book-title><lang>ru-RU</lang></title-info></description>
<body><section id="chapter"><p>Ordinary prose</p><poem><stanza><v>First verse</v><v>Second verse</v></stanza>
<text-author>Poet</text-author></poem><p xml:lang="en">English paragraph</p><p><code>int x = 0;</code></p>
<empty-line/><p>After blank</p></section></body></FictionBook>)";
  const auto document = loadFb2(bytes(SOURCE), {});
  check(document.language == "ru-RU", "FB2 declared language was lost");
  check(paragraph(document, "Ordinary prose").role == ParagraphRole::PROSE, "FB2 prose role was lost");
  check(paragraph(document, "First verse").role == ParagraphRole::VERSE &&
          paragraph(document, "Second verse").role == ParagraphRole::VERSE,
        "FB2 stanza/verse role was lost");
  check(paragraph(document, "Poet").role == ParagraphRole::CAPTION, "FB2 attribution became prose");
  check(paragraph(document, "English paragraph").language == "en", "FB2 paragraph xml:lang was lost");
  check(paragraph(document, "int x = 0;").codeGroup != 0, "FB2 code classification changed");
  check(document.blocks.size() == 8 && document.legacyBlockIndices == std::vector<std::size_t>({0, 1, 2, 3, 4, 5, 7}),
        "Semantic metadata renumbered FB2 blocks or legacy positions");
}

Document markup(std::string_view source, bool xhtml) {
  Document document;
  const Limits limits;
  BlockWriter writer(document, limits);
  const auto image = [](std::string_view uri) {
    return std::string(uri);
  };
  if (xhtml)
    appendXhtml(bytes(source), writer, image, {}, limits, [](std::size_t) {
    });
  else
    appendHtml(bytes(source), writer, image);
  return document;
}

void markupSemantics() {
  constexpr std::string_view SOURCE =
    R"(<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" xml:lang="en-GB">
<head><style>section {text-indent:0;} .zero {margin:0;}</style></head><body><section>
<p>Inherited language</p><div lang="ru"><p>Russian paragraph</p></div><p class="zero">Authored zero</p>
<p>Following zero</p><figure><figcaption>Figure caption</figcaption></figure>
<div epub:type="z3998:poem"><p>Explicit verse</p></div><p class="poem">Generic class</p>
<blockquote><p>Quoted prose</p></blockquote><ul><li><p>List prose</p></li></ul><table><tr><td><p>Table prose</p></td></tr></table><pre><code>int main() {}</code></pre></section></body></html>)";
  for (const bool xhtml : {false, true}) {
    const auto document = markup(SOURCE, xhtml);
    const auto &ordinary = paragraph(document, "Inherited language");
    check(ordinary.role == ParagraphRole::PROSE && ordinary.language == "en-GB", "Root markup language was lost");
    check(ordinary.authoredGeometry.firstLineIndent && ordinary.geometry.firstLineIndent == 0,
          "Inherited authored zero indent was lost");
    const auto &zero = paragraph(document, "Authored zero");
    check(zero.authoredGeometry.leftInset && zero.authoredGeometry.rightInset && zero.authoredGeometry.spaceBefore &&
            zero.authoredGeometry.spaceAfter && zero.geometry.leftInset == 0 && zero.geometry.spaceAfter == 0,
          "CSS explicit zero margins lost presence");
    check(paragraph(document, "Following zero").authoredGeometry.spaceBefore, "Collapsed authored zero lost presence");
    check(paragraph(document, "Russian paragraph").language == "ru", "Nested markup language override was lost");
    check(paragraph(document, "Figure caption").role == ParagraphRole::CAPTION, "Figure caption became prose");
    check(paragraph(document, "Explicit verse").role == ParagraphRole::VERSE, "Explicit verse role was lost");
    check(paragraph(document, "Generic class").role == ParagraphRole::PROSE, "Arbitrary CSS class invented verse");
    check(paragraph(document, "int main() {}").codeGroup != 0, "Markup code classification changed");
    for (const auto caption : {"Quoted prose", "List prose", "Table prose"}) {
      check(paragraph(document, caption).role == ParagraphRole::AUTO,
            "Nested structural paragraph became ordinary prose");
    }
  }
}

void markupLineBreakSemantics() {
  constexpr std::string_view SOURCE =
    R"(<html xmlns="http://www.w3.org/1999/xhtml"><body><p data-type="verse" xml:lang="ru" align="left" style="text-indent:0; margin-left:10%; margin-right:5%; margin-top:0; margin-bottom:0">Verse first<br/>Verse second<br/>Verse third</p><p>Following prose</p></body></html>)";

  for (const bool xhtml : {false, true}) {
    const auto document = markup(SOURCE, xhtml);
    check(document.blocks.size() == 4, "Restoring line metadata changed canonical block boundaries");
    const auto &first = paragraph(document, "Verse first");
    for (const auto caption : {"Verse first", "Verse second", "Verse third"}) {
      const auto &line = paragraph(document, caption);
      check(line.role == ParagraphRole::VERSE && line.language == "ru" && line.alignment == Alignment::LEFT,
            "Markup line break lost verse, natural language or authored alignment");
      check(line.geometry == first.geometry && line.authoredGeometry.leftInset && line.authoredGeometry.rightInset &&
              line.authoredGeometry.firstLineIndent && line.authoredGeometry.spaceBefore &&
              line.authoredGeometry.spaceAfter,
            "Markup line break lost authored geometry or explicit zero presence");
    }
    check(paragraph(document, "Following prose").role == ParagraphRole::PROSE &&
            paragraph(document, "Following prose").language.empty(),
          "Verse continuation metadata leaked into the following paragraph");
  }
}

void markupInlineImageSemantics() {
  constexpr std::string_view SOURCE =
    R"(<html xmlns="http://www.w3.org/1999/xhtml"><body><p data-type="verse" lang="en" style="text-indent:0; margin-left:10%; margin-top:0; margin-bottom:0">Before image<img src="synthetic.png"/>After image</p></body></html>)";
  for (const bool xhtml : {false, true}) {
    const auto document = markup(SOURCE, xhtml);
    check(document.blocks.size() == 3 && std::holds_alternative<ImageBlock>(document.blocks[1]),
          "Inline-image metadata restoration reordered canonical blocks");
    const auto &before = paragraph(document, "Before image");
    const auto &after = paragraph(document, "After image");
    check(after.role == before.role && after.role == ParagraphRole::VERSE && after.language == "en" &&
            after.geometry == before.geometry && after.authoredGeometry.firstLineIndent &&
            after.authoredGeometry.leftInset && after.authoredGeometry.spaceBefore && after.authoredGeometry.spaceAfter,
          "Inline image lost enclosing verse, language or authored geometry");
  }
}

void boundedLanguageMetadata() {
  check(declaredNaturalLanguage(" \tzh-Hant-TW\n ") == "zh-Hant-TW", "Declared language whitespace was not trimmed");
  check(declaredNaturalLanguage("en_US").empty() && declaredNaturalLanguage("en--GB").empty(),
        "Unsupported natural-language syntax must become unknown");
  const std::string oversized(MAX_DECLARED_LANGUAGE_BYTES + 1, 'a');
  check(declaredNaturalLanguage(oversized).empty(), "Oversized natural-language tag was admitted");
  std::string source = "<html xmlns=\"http://www.w3.org/1999/xhtml\" xml:lang=\"" + oversized + "\"><body>";
  constexpr std::size_t PARAGRAPHS = 1000;
  for (std::size_t index = 0; index < PARAGRAPHS; ++index)
    source += "<p>Bounded language</p>";
  source += "</body></html>";
  for (const bool xhtml : {false, true}) {
    const auto document = markup(source, xhtml);
    check(document.blocks.size() == PARAGRAPHS, "Rejecting language metadata changed block admission");
    for (const auto &block : document.blocks) {
      check(std::get<Paragraph>(block).language.empty(), "Inherited oversized language was copied into a paragraph");
    }
  }
  const auto fb2 = loadFb2(bytes("<FictionBook><description><title-info><lang>" + oversized +
                                 "</lang></title-info></description><body><p>Prose</p></body></FictionBook>"),
                           {});
  check(fb2.language.empty(), "Oversized FB2 metadata language was retained");

  Document document;
  Limits limits;
  limits.maxExpandedBytes = 4;
  BlockWriter writer(document, limits);
  for (unsigned index = 0; index < 2; ++index) {
    writer.semantics(ParagraphRole::PROSE, {}, "en");
    writer.text("x", {});
    writer.flush();
  }
  try {
    writer.semantics(ParagraphRole::PROSE, {}, "en");
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::LIMIT_EXCEEDED && document.blocks.size() == 2,
          "Natural-language copy budget did not fail before model growth");
    return;
  }
  throw std::runtime_error("Unbounded-output writer ignored the cumulative natural-language copy budget");
}

void epubLanguage() {
  const auto document = loadArchive(
    archive(
      {{"mimetype", "application/epub+zip"},
       {"META-INF/container.xml",
        R"(<container><rootfiles><rootfile full-path="package.opf"/></rootfiles></container>)"},
       {"package.opf",
        R"(<package xmlns:dc="http://purl.org/dc/elements/1.1/"><metadata><dc:title>Book</dc:title><dc:language>en-US</dc:language></metadata><manifest><item id="text" href="chapter.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="text"/></spine></package>)"},
       {"chapter.xhtml", R"(<html xmlns="http://www.w3.org/1999/xhtml"><body><p>EPUB prose</p></body></html>)"}}),
    BookFormat::EPUB, {});
  check(document.language == "en-US", "EPUB package language was lost");
  check(paragraph(document, "EPUB prose").language.empty(), "Absent chapter language must inherit the document");
}

void rtfGeometry() {
  constexpr std::string_view SOURCE = R"({\rtf1\ansi{\stylesheet{\s1\fi0\sb0\sa0 Zero;}}
\pard\s1 Styled zero\par\pard\li0\ri0\fi0\sb0\sa0 Direct zero\par\pard Ordinary prose\par})";
  const auto document = loadRtf(bytes(SOURCE), {});
  const auto &styled = paragraph(document, "Styled zero");
  check(styled.authoredGeometry.firstLineIndent && styled.authoredGeometry.spaceBefore &&
          styled.authoredGeometry.spaceAfter,
        "RTF style zero presence was lost");
  const auto &direct = paragraph(document, "Direct zero");
  check(direct.authoredGeometry.leftInset && direct.authoredGeometry.rightInset &&
          direct.authoredGeometry.firstLineIndent && direct.authoredGeometry.spaceBefore &&
          direct.authoredGeometry.spaceAfter,
        "RTF direct zero presence was lost");
  check(!paragraph(document, "Ordinary prose").authoredGeometry.firstLineIndent,
        "RTF pard must clear authored geometry");
}

void checkZeroGeometry(const Paragraph &value) {
  check(value.authoredGeometry.leftInset && value.geometry.leftInset > 0 && value.authoredGeometry.rightInset &&
          value.geometry.rightInset == 0 && value.authoredGeometry.firstLineIndent &&
          value.geometry.firstLineIndent == 0 && value.authoredGeometry.spaceBefore &&
          value.geometry.spaceBefore == 0 && value.authoredGeometry.spaceAfter && value.geometry.spaceAfter == 0,
        "Office inheritance or authored zero was lost");
}

void docxGeometry() {
  const auto document = loadOfficeBook(
    archive(
      {{"[Content_Types].xml",
        R"(<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>)"},
       {"_rels/.rels",
        R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="main" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/></Relationships>)"},
       {"word/_rels/document.xml.rels",
        R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="styles" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/></Relationships>)"},
       {"word/styles.xml",
        R"(<w:styles xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:style w:type="paragraph" w:styleId="Base"><w:pPr><w:ind w:left="720" w:firstLine="360"/><w:spacing w:before="240" w:after="480"/></w:pPr></w:style><w:style w:type="paragraph" w:styleId="Child"><w:basedOn w:val="Base"/><w:pPr><w:ind w:firstLine="0"/><w:spacing w:after="0"/></w:pPr></w:style></w:styles>)"},
       {"word/document.xml",
        R"(<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body><w:p><w:pPr><w:pStyle w:val="Child"/><w:ind w:right="0"/><w:spacing w:before="0"/></w:pPr><w:r><w:t>Inherited and direct zero</w:t></w:r></w:p><w:p><w:r><w:t>Ordinary prose</w:t></w:r></w:p></w:body></w:document>)"}}),
    BookFormat::DOCX, {});
  checkZeroGeometry(paragraph(document, "Inherited and direct zero"));
  check(!paragraph(document, "Ordinary prose").authoredGeometry.firstLineIndent, "DOCX prose gained author geometry");
}

void odtGeometry() {
  const auto document = loadOfficeBook(
    archive(
      {{"mimetype", "application/vnd.oasis.opendocument.text"}, {"META-INF/manifest.xml", R"(<m:manifest xmlns:m="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0"><m:file-entry m:full-path="/" m:media-type="application/vnd.oasis.opendocument.text"/><m:file-entry m:full-path="content.xml" m:media-type="text/xml"/></m:manifest>)"}, {"content.xml", R"(<o:document-content xmlns:o="urn:oasis:names:tc:opendocument:xmlns:office:1.0" xmlns:t="urn:oasis:names:tc:opendocument:xmlns:text:1.0" xmlns:s="urn:oasis:names:tc:opendocument:xmlns:style:1.0" xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0"><o:automatic-styles><s:style s:name="Base" s:family="paragraph"><s:paragraph-properties fo:margin-left="1cm" fo:text-indent="0.5cm" fo:margin-top="12pt" fo:margin-bottom="24pt"/></s:style><s:style s:name="Child" s:family="paragraph" s:parent-style-name="Base"><s:paragraph-properties fo:margin-right="0cm" fo:text-indent="0cm" fo:margin-top="0pt" fo:margin-bottom="0pt"/></s:style></o:automatic-styles><o:body><o:text><t:p t:style-name="Child">Inherited zero</t:p><t:p>Ordinary prose</t:p></o:text></o:body></o:document-content>)"}}),
    BookFormat::ODT, {});
  checkZeroGeometry(paragraph(document, "Inherited zero"));
  check(!paragraph(document, "Ordinary prose").authoredGeometry.firstLineIndent, "ODT prose gained author geometry");
}
} // namespace

int main() {
  try {
    fb2Semantics();
    markupSemantics();
    markupLineBreakSemantics();
    markupInlineImageSemantics();
    boundedLanguageMetadata();
    epubLanguage();
    rtfGeometry();
    docxGeometry();
    odtGeometry();
    std::cout << "Reflow structural roles, language inheritance and authored geometry passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Typography semantic test failure: " << error.what() << '\n';
    return 1;
  }
}
