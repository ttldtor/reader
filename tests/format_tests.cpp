// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/document.hpp"
#include "reader/syntax.hpp"

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

std::string textOf(const reader::Document &document) {
  std::string result;

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      for (const auto &span : paragraph->spans)
        result += span.text;
      result += '\n';
    }
  }

  return result;
}

std::string blockText(const reader::Document &document, std::size_t index) {
  check(index < document.blocks.size(), "Navigation target must name a real source block");

  std::string text;

  if (const auto *paragraph = std::get_if<reader::Paragraph>(&document.blocks[index])) {
    for (const auto &span : paragraph->spans)
      text += span.text;
  }

  return text;
}

void checkLink(const reader::Document &document, std::string_view caption, std::string_view expectedText) {
  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (span.text.find(caption) == std::string::npos)
          continue;

        check(!span.link.empty(), "Internal note text must retain a navigation target");

        const auto found = document.anchors.find(span.link);

        check(found != document.anchors.end(), "Internal note target must resolve");
        check(blockText(document, found->second).find(expectedText) != std::string::npos,
              "Note target must resolve to the original note source block");

        return;
      }
    }
  }

  throw std::runtime_error("Expected linked note caption is missing");
}

void checkContents(const reader::Document &document, std::size_t index, std::string_view caption,
                   std::string_view expectedText, unsigned depth) {
  check(index < document.contents.size(), "Expected original contents entry is missing");

  const auto &entry = document.contents[index];
  const auto found = document.anchors.find(entry.target);

  check(entry.title == caption, "Original contents caption must be preserved");
  check(entry.depth == depth, "Original contents hierarchy must be preserved");
  check(found != document.anchors.end(), "Contents target must resolve");

  const auto targetText = blockText(document, found->second);

  if (targetText.find(expectedText) == std::string::npos) {
    throw std::runtime_error("Contents '" + entry.title + "' resolves to '" + targetText + "', expected '" +
                             std::string(expectedText) + "'");
  }
}

void checkPicture(const reader::Document &document) {
  bool found{};

  for (const auto &block : document.blocks) {
    if (const auto *picture = std::get_if<reader::ImageBlock>(&block)) {
      const auto resource = document.resources.find(picture->resource);

      check(resource != document.resources.end(), "Image resource must be owned by the document");
      check(resource->second.mediaType == "image/png", "Fixture picture MIME must be PNG");
      check(resource->second.bytes.size() > 32 && resource->second.bytes[0] == 137,
            "Fixture picture must retain real encoded PNG bytes");
      found = true;
    }
  }

  check(found, "Expected a real illustration in the document block stream");
}

void anchorStyles(const std::filesystem::path &samples) {
  const auto document = reader::loadBook(samples / "format-code.epub");

  bool internal{}, external{}, authored{};

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (span.text.find("Anchor paragraph") != std::string::npos ||
            span.text.find("Named anchor") != std::string::npos || span.text.find("empty href") != std::string::npos) {
          check(!span.underline, "Anchor-only and empty-href text must not acquire underline");
        }

        if (span.text.find("Internal link") != std::string::npos) {
          check(span.underline && !span.link.empty(), "Internal hyperlinks retain underline and navigation");
          internal = true;
        }

        if (span.text.find("External link") != std::string::npos) {
          check(span.underline && span.link.empty(), "External hyperlinks retain underline without navigation");
          external = true;
        }

        if (span.text.find("Authored underline") != std::string::npos) {
          check(span.underline, "Authored underline must survive");
          authored = true;
        }
      }
    }
  }

  check(internal && external && authored, "All hyperlink and authored style cases must be present");
  checkLink(document, "Internal link", "Anchor paragraph.");
}

void codeFormatting(const std::filesystem::path &samples) {
  const auto document = reader::loadBook(samples / "format-code.epub");

  bool inlineCode{}, blockCode{}, emptyCode{};

  for (std::size_t index = 0; index < document.blocks.size(); ++index) {
    const auto *paragraph = std::get_if<reader::Paragraph>(&document.blocks[index]);

    if (!paragraph)
      continue;

    const auto text = blockText(document, index);

    if (text.find("alpha();") != std::string::npos) {
      check(paragraph->preformatted, "PRE must own a dedicated preformatted paragraph");
      check(text == "  alpha();\n\tbeta();\n\n  bold();\n  <end> 世界é",
            "PRE must preserve raw newlines, blank lines, indentation, tabs, BR and decoded entities");
      check(index > 0 && blockText(document, index - 1) == "Before inline_code() after.",
            "PRE must start after the preceding prose paragraph");
      check(index + 1 < document.blocks.size() && blockText(document, index + 1) == "After code.",
            "PRE must end before the following prose paragraph");

      for (const auto &span : paragraph->spans)
        check(span.code, "Nested CODE style must survive inside PRE");

      blockCode = true;
    }

    if (paragraph->preformatted && text.empty())
      emptyCode = true;

    for (const auto &span : paragraph->spans) {
      if (span.text.find("inline_code()") != std::string::npos) {
        check(span.code && !paragraph->preformatted, "Inline CODE must not change prose whitespace semantics");
        inlineCode = true;
      }
    }
  }

  check(inlineCode && blockCode && emptyCode, "Inline, block and empty code cases must be retained");
}

void xhtmlSemantics(const std::filesystem::path &samples) {
  auto document = reader::loadBook(samples / "format-xhtml.epub");
  const auto original = textOf(document);
  std::size_t ordinary{}, foreign{}, images{};
  bool prefix{}, entities{}, cdata{}, listing{}, spaces{};

  for (std::size_t index = 0; index < document.blocks.size(); ++index) {
    const auto *paragraph = std::get_if<reader::Paragraph>(&document.blocks[index]);

    if (!paragraph) {
      if (std::holds_alternative<reader::ImageBlock>(document.blocks[index])) {
        ++images;
      }

      continue;
    }

    const auto text = blockText(document, index);

    for (const auto &span : paragraph->spans) {
      for (const auto marker : {"Ordinary after empty tags.", "Plain following paragraph.", "Prefix after code.",
                                "Final ordinary paragraph."}) {
        if (span.text.find(marker) != std::string::npos) {
          check(!span.code && !span.italic, "Empty XHTML elements leaked formatting into prose");
          ++ordinary;
        }
      }

      if (span.text.find("remains ordinary.") != std::string::npos) {
        check(!span.code, "Foreign namespace code acquired XHTML styling");
        ++foreign;
      }

      if (span.text.find("real_inline()") != std::string::npos) {
        check(span.code, "Prefixed XHTML CODE lost its semantic role");
        prefix = true;
      }
    }

    if (text.find("Foreign title") != std::string::npos) {
      check(paragraph->heading == 0, "Foreign title became an XHTML heading");
    }

    if (text.starts_with("Entities:")) {
      check(text == "Entities: A\xc2\xa0"
                    "B \xe2\x80\x94 \xce\xb1 &nbsp; &amp; <em> \" '.",
            "XHTML entities were lost, expanded twice or parsed as markup");
      entities = true;
    }

    if (text.starts_with("CDATA literal:")) {
      check(text == "CDATA literal: <code/> &nbsp; &amp;", "CDATA was parsed as entity markup");
      cdata = true;
    }

    if (text.find("print(") != std::string::npos) {
      check(paragraph->preformatted && text == "  return 42\n\tprint(\"A & B\")\n",
            "XML PRE indentation, newlines or attribute decoding was lost");
      check(paragraph->codeLanguage == "python", "XML language attribute did not decode exactly once");
      listing = true;
    }

    if (text.find("indent()") != std::string::npos) {
      check(text == "    indent()", "Whitespace-only XML code node was dropped");
      spaces = true;
    }
  }

  check(ordinary == 4 && foreign == 2 && images == 2 && prefix && entities && cdata && listing && spaces,
        "XHTML semantic cases were not all retained");
  check(document.resources.size() == 1, "SVG raster wrapper did not reuse its canonical resource");
  checkPicture(document);
  checkLink(document, "XHTML note", "XML note source.");
  checkContents(document, 0, "XHTML contract", "XHTML contract", 0);
  checkContents(document, 1, "Prefixed listing", "Prefixed listing", 0);
  reader::highlightCode(document);
  check(textOf(document) == original, "Highlighting changed parsed XHTML source text");
  bool authoredKeyword{};

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (span.text == "return") {
          check(span.authoredToken == reader::CodeToken::KEYWORD && span.token == reader::CodeToken::KEYWORD,
                "XHTML authored token roles did not survive shared traversal");
          authoredKeyword = true;
        }
      }
    }
  }

  check(authoredKeyword, "Expected authored XHTML keyword missing");
}

void publisherCodePresentation(const std::filesystem::path &samples) {
  for (const auto mode : {"xhtml", "html"}) {
    const auto filename = std::string("format-publisher-") + mode + ".epub";
    auto document = reader::loadBook(samples / filename);
    const auto paragraph = [&](std::string_view id) -> const reader::Paragraph & {
      const auto found = document.anchors.find(std::string("text.") + mode + "#" + std::string(id));

      check(found != document.anchors.end(), "Publisher source anchor was lost");

      return std::get<reader::Paragraph>(document.blocks.at(found->second));
    };

    const auto content = [](const reader::Paragraph &paragraph) {
      std::string text;

      for (const auto &span : paragraph.spans) {
        text += span.text;
      }

      return text;
    };

    check(paragraph("css-code").preformatted && content(paragraph("css-code")) == "  value = 42\n    puts value",
          "External CSS failed to preserve source indentation and line feeds");
    check(paragraph("mono-code").preformatted && paragraph("mono-code").codeCandidate &&
            paragraph("mono-code").codeLanguage.empty(),
          "Monospace code evidence did not preserve source without fabricating author language");
    check(paragraph("inline-source").preformatted && paragraph("inline-attr").preformatted &&
            paragraph("priority").preformatted && !paragraph("priority-inline").preformatted,
          "Publisher stylesheet/inline/important cascade failed");

    const auto prefix = std::string("text.") + mode + "#";

    check(document.anchors.at(prefix + "inherited") == document.anchors.at(prefix + "inline-source") + 1,
          "A CSS container fabricated an empty source paragraph before its block child");
    check(paragraph("inherited").preformatted && !paragraph("reset").preformatted && paragraph("reset").codeGroup == 0,
          "Block whitespace inheritance/reset lost paragraph boundaries");
    check(paragraph("semantic-pre").preformatted && paragraph("styled-heading").heading == 2,
          "CSS normal or pre text erased semantic PRE/heading metadata");
    check(paragraph("case").preformatted == (std::string_view(mode) == "html"),
          "HTML and XHTML type-selector case policy was confused");

    for (const auto id : {"mono", "unsupported", "print-only", "disabled-only", "not-css", "before-ruby", "after-ruby",
                          "truncated", "not-code"}) {
      check(!paragraph(id).preformatted && paragraph(id).codeGroup == 0,
            "Publisher font, unsupported CSS or Ruby prose became code");
    }

    for (const auto &[first, last] : std::vector<std::pair<std::string_view, std::string_view>>{
           {"ruby-start", "ruby-end"}, {"ruby-class", "ruby-class-end"}, {"ruby-module", "ruby-module-end"}}) {
      check(paragraph(first).codeGroup != 0 && paragraph(first).preformatted && paragraph(first).codeCandidate &&
              paragraph(first).codeLanguage.empty() && paragraph(first).codeGroup == paragraph(last).codeGroup,
            "Balanced publisher Ruby paragraphs did not form one conservative region");
    }

    check(content(paragraph("ruby-yield")) == "  yield", "Ruby source indentation was not preserved");
    checkLink(document, "After example", "После примера");

    const auto originalText = textOf(document);

    reader::highlightCode(document);
    check(textOf(document) == originalText && paragraph("ruby-start").syntaxLanguage == "ruby",
          "Publisher extraction/inference changed source or failed Ruby highlighting");

    for (const auto budget : {std::size_t{0}, std::size_t{1}}) {
      reader::Limits bounded;

      bounded.maxStyleMatchSteps = budget;

      const auto fallback = reader::loadBook(samples / filename, bounded);
      const auto block = fallback.anchors.at(std::string("text.") + mode + "#css-code");
      const auto semantic = fallback.anchors.at(std::string("text.") + mode + "#semantic-pre");

      check(!std::get<reader::Paragraph>(fallback.blocks.at(block)).preformatted &&
              std::get<reader::Paragraph>(fallback.blocks.at(semantic)).preformatted,
            "CSS work exhaustion did not fall back before publishing styles");
    }

    reader::Limits disabled;

    disabled.maxStyleBytes = 0;

    const auto noStyles = reader::loadBook(samples / filename, disabled);
    const auto cssBlock = noStyles.anchors.at(std::string("text.") + mode + "#css-code");
    const auto preBlock = noStyles.anchors.at(std::string("text.") + mode + "#semantic-pre");

    check(!std::get<reader::Paragraph>(noStyles.blocks.at(cssBlock)).preformatted &&
            std::get<reader::Paragraph>(noStyles.blocks.at(preBlock)).preformatted,
          "Disabling optional CSS did not retain semantic markup");
  }
}

void percentFragmentNavigation(const std::filesystem::path &samples) {
  for (const auto name : {"format-percent-nav.epub", "format-percent-ncx.epub"}) {
    const auto document = reader::loadBook(samples / name);

    checkLink(document, "Raw percent link", "Literal percent target.");
    checkLink(document, "Malformed mixed link", "Malformed mixed target.");
    checkLink(document, "Raw hex link", "Literal hex target.");
    checkLink(document, "Encoded literal hex link", "Literal hex target.");
    checkLink(document, "Unicode link", "Unicode target.");
    checkLink(document, "Encoded space link", "Space target.");
    checkLink(document, "Single decode link", "Single decode target.");
    checkLink(document, "Outside spine note", "Outside spine note target.");
    checkLink(document, "Literal control spelling link", "Literal control spelling target.");
    checkContents(document, 0, "Encoded contents", "Space target.", 0);
    checkContents(document, 1, "Literal contents", "Literal hex target.", 0);
    bool unusable{}, orphan{};

    for (const auto &block : document.blocks) {
      if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
        for (const auto &span : paragraph->spans) {
          if (span.text.find("Orphan encoded link") != std::string::npos) {
            check(span.link == "text.xhtml#missing%41" && !document.anchors.contains(span.link),
                  "An unresolved encoded fragment was decoded speculatively");
            orphan = true;
          }

          if (span.text.find("Unusable control link") != std::string::npos) {
            check(span.link.empty(), "A decoded control fragment retained an active link");
            unusable = true;
          }
        }
      }
    }

    check(unusable && orphan, "Unusable or orphan fragment link lost its visible text");
  }
}

void publisherLanguageHints(const std::filesystem::path &samples) {
  auto document = reader::loadBook(samples / "format-syntax.epub");

  bool language{}, keyword{}, string{}, comment{}, prose{};

  for (const auto &block : document.blocks) {
    const auto *paragraph = std::get_if<reader::Paragraph>(&block);

    if (!paragraph) {
      continue;
    }

    language = language || paragraph->codeLanguage == "d";

    for (const auto &span : paragraph->spans) {
      if (paragraph->codeLanguage == "d") {
        keyword = keyword || (span.text == "int" && span.authoredToken == reader::CodeToken::KEYWORD);
        string = string || (span.text == "\"hello\"" && span.authoredToken == reader::CodeToken::STRING);
        comment = comment || span.authoredToken == reader::CodeToken::COMMENT;
      }

      if (span.text.find("ordinary_d_label") != std::string::npos) {
        check(!span.code && span.authoredToken == reader::CodeToken::NONE,
              "Publisher token classes styled ordinary prose");
        prose = true;
      }
    }
  }

  check(language && keyword && string && comment && prose, "Registered-language publisher metadata was not preserved");
  reader::highlightCode(document);
  bool authorPriority{};

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      authorPriority = authorPriority || (paragraph->codeLanguage == "d" && paragraph->syntaxLanguage == "d" &&
                                          paragraph->languageSource == reader::CodeLanguageSource::AUTHOR);
    }
  }

  check(authorPriority, "Publisher language metadata lost author priority");
}

void legacyTeletype(const std::filesystem::path &samples) {
  for (const auto *name : {"format-tt.epub"}) {
    const auto document = reader::loadBook(samples / name);

    bool inlineText{}, wholeParagraph{}, preformattedText{}, followingText{};

    for (std::size_t index = 0; index < document.blocks.size(); ++index) {
      const auto *paragraph = std::get_if<reader::Paragraph>(&document.blocks[index]);

      if (!paragraph)
        continue;

      const auto text = blockText(document, index);

      for (const auto &span : paragraph->spans) {
        if (span.text.find("legacy_name()") != std::string::npos) {
          check(span.code && span.bold, "Legacy TT must retain inline code contrast and nested bold");
          check(!paragraph->preformatted && text == "Plain legacy_name() after.",
                "Inline TT must preserve its authored prose paragraph");
          inlineText = true;
        }

        if (span.text.find("Plain") != std::string::npos || span.text.find("after.") != std::string::npos)
          check(!span.code && !span.bold, "Legacy TT and nested bold must not leak into surrounding prose");
      }

      if (text.find("old call();") != std::string::npos) {
        check(!paragraph->preformatted && text == "old call(); next();",
              "TT alone must retain ordinary whitespace collapsing");

        for (const auto &span : paragraph->spans)
          check(span.code, "Whole-paragraph TT must use the same inline contrast");

        wholeParagraph = true;
      }

      if (text.find("keep();") != std::string::npos) {
        check(paragraph->preformatted && text == "  keep();\n\tindent();",
              "PRE containing TT must preserve authored indentation and newlines");

        for (const auto &span : paragraph->spans)
          check(span.code, "TT must retain inline contrast inside PRE");

        preformattedText = true;
      }

      if (text == "Plain following.")
        followingText = true;
    }

    check(inlineText && wholeParagraph && preformattedText && followingText,
          "All original EPUB teletype cases must be present");
  }
}

void preformattedImage(const std::filesystem::path &samples) {
  const auto document = reader::loadBook(samples / "format-code.epub");

  bool found{};

  for (std::size_t index = 1; index + 2 < document.blocks.size(); ++index) {
    if (!std::holds_alternative<reader::ImageBlock>(document.blocks[index]) ||
        blockText(document, index - 1) != "before")
      continue;

    const auto &prefix = std::get<reader::Paragraph>(document.blocks[index - 1]);
    const auto &suffix = std::get<reader::Paragraph>(document.blocks[index + 1]);
    const auto &outside = std::get<reader::Paragraph>(document.blocks[index + 2]);

    check(prefix.preformatted && blockText(document, index - 1) == "before",
          "Code before an embedded image must remain preformatted");
    check(suffix.preformatted && blockText(document, index + 1) == "\n  after\n\tend",
          "Code after an embedded image must retain PRE context, newlines and indentation");
    check(!outside.preformatted && blockText(document, index + 2) == "Outside image code.",
          "PRE context must end before following prose");

    for (const auto &span : suffix.spans)
      check(span.code, "Code style must survive an embedded image");

    found = true;
  }

  check(found, "Expected embedded PRE image is missing");
}

void preformattedTerminalImage(const std::filesystem::path &samples) {
  const auto document = reader::loadBook(samples / "format-code.epub");

  bool found{};

  for (std::size_t index = 1; index + 1 < document.blocks.size(); ++index) {
    if (!std::holds_alternative<reader::ImageBlock>(document.blocks[index]) ||
        blockText(document, index - 1) != "terminal")
      continue;

    const auto &outside = std::get<reader::Paragraph>(document.blocks[index + 1]);

    check(!outside.preformatted && blockText(document, index + 1) == "Outside terminal image.",
          "A terminal PRE image must not insert an unauthored empty code paragraph");
    found = true;
  }

  check(found, "Expected terminal PRE image is missing");
}

void nativeMobi(const std::filesystem::path &samples) {
  for (const auto *name :
       {"format-original.mobi", "format-palmdoc.mobi", "format-filepos.mobi", "format-heading-collision.mobi"}) {
    const auto document = reader::loadBook(samples / name);
    const auto text = textOf(document);

    check(document.format == reader::BookFormat::MOBI, "MOBI family must retain format identity");
    check(text.find("MOBI original") != std::string::npos, "MOBI heading disappeared");
    check(text.find("bold & text") != std::string::npos, "MOBI HTML emphasis/entity text disappeared");
    checkPicture(document);
    checkLink(document, "MOBI note", "MOBI footnote source text.");
  }

  reader::Limits singleBlockLimits;

  singleBlockLimits.maxBlocks = 1;

  const auto singleBlock = reader::loadBook(samples / "format-single-block.mobi", singleBlockLimits);

  check(singleBlock.blocks.size() == 1 && textOf(singleBlock).find("One authored paragraph.") != std::string::npos,
        "MOBI metadata records must not consume the Reader logical-block limit");

  const auto targetInsideLink = reader::loadBook(samples / "format-link-target.mobi");

  checkLink(targetInsideLink, "BEFORE", "BEFORE TARGET AFTER");
  checkLink(targetInsideLink, "AFTER", "BEFORE TARGET AFTER");

  const auto legacy = reader::loadBook(samples / "format-cp1252.mobi");

  check(textOf(legacy).find("café €") != std::string::npos, "MOBI Windows-1252 must become UTF-8");
  checkPicture(legacy);

  const auto flat = reader::loadBook(samples / "format-kf8.azw3");

  checkLink(flat, "KF8 note", "KF8 footnote source text.");
  checkPicture(flat);

  const auto teletype = reader::loadBook(samples / "format-tt.mobi");

  bool code{};

  for (const auto &block : teletype.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        code = code || span.code;
      }
    }
  }

  check(code, "MOBI TT/code contrast must survive the native adapter");

  const auto structured = reader::loadBook(samples / "format-native-kf8.azw3");
  const auto text = textOf(structured);

  check(structured.title == "Original independent KF8 corpus", "KF8 authored title disappeared");
  check(structured.author == "Reader Fixture Author", "KF8 authored author disappeared");
  check(text.find("Alpha section marker.") < text.find("Note destination survives reconstruction."),
        "KF8 fragments must remain in source reading order");
  check(text.find("Note destination survives reconstruction.") < text.find("Omega section marker."),
        "KF8 chapter order must remain intact");
  check(text.find("Final independent fragment marker.") != std::string::npos, "KF8 final fragment disappeared");
  checkLink(structured, "note jump", "Note destination survives reconstruction.");
  checkContents(structured, 0, "First authored chapter", "Alpha section marker.", 0);
  checkContents(structured, 1, "Second authored chapter", "Omega section marker.", 0);

  bool jpeg{};

  for (const auto &[id, resource] : structured.resources) {
    jpeg = jpeg || (resource.mediaType == "image/jpeg" && resource.bytes.size() > 32);
  }

  check(jpeg, "KF8 encoded JPEG must pass through owning Reader resources");
}

void codeMetadata(const std::filesystem::path &samples) {
  auto document = reader::loadBook(samples / "format-syntax.epub");
  const auto originalText = textOf(document);
  const auto originalAnchors = document.anchors;
  const auto originalBlocks = document.blocks.size();

  bool language{}, authoredKeyword{}, candidate{}, mixedProse{}, unknown{};
  std::size_t candidateGroup{};
  unsigned candidateParagraphs{};

  for (const auto &block : document.blocks) {
    const auto *paragraph = std::get_if<reader::Paragraph>(&block);

    if (!paragraph) {
      continue;
    }

    if (paragraph->codeLanguage == "cpp") {
      language = paragraph->codeGroup != 0 && !paragraph->codeCandidate && paragraph->preformatted;

      for (const auto &span : paragraph->spans) {
        if (span.text == "return") {
          authoredKeyword = span.authoredToken == reader::CodeToken::KEYWORD;
        }
      }
    }

    if (paragraph->codeCandidate) {
      candidate = true;

      if (candidateGroup == 0) {
        candidateGroup = paragraph->codeGroup;
      }

      check(paragraph->codeGroup == candidateGroup, "Controller lines must share a code region");
      ++candidateParagraphs;
    }

    for (const auto &span : paragraph->spans) {
      if (span.text.find("Mixed prose") != std::string::npos) {
        mixedProse = paragraph->codeGroup == 0;
      }
    }

    for (const auto &span : paragraph->spans) {
      if (span.text.find("Before inline") != std::string::npos) {
        check(paragraph->codeGroup == 0, "Inline sourceCode/programlisting classes must not capture surrounding prose");
      }
    }

    for (const auto &span : paragraph->spans) {
      if (span.text.find("large inherited language") != std::string::npos ||
          span.text.find("oversized language") != std::string::npos) {
        check(paragraph->codeLanguage.empty(), "Oversized optional language hints must be ignored");
      }
    }

    for (const auto &span : paragraph->spans) {
      if (span.text.find("console comment") != std::string::npos) {
        check(span.authoredToken == reader::CodeToken::COMMENT, "Pygments c must retain its authored comment role");
      }

      if (span.text.find("console output") != std::string::npos) {
        check(paragraph->codeLanguage == "console" && span.authoredToken == reader::CodeToken::OUTPUT,
              "Author token classes go/c must not override an explicit enclosing language");
      }
    }

    unknown = unknown || paragraph->codeLanguage == "unknown-language";
  }

  check(language && authoredKeyword && candidate && candidateParagraphs >= 4 && mixedProse && unknown,
        "HTML author metadata and conservative TT-region boundaries must survive loading");
  reader::highlightCode(document);
  check(textOf(document) == originalText && document.anchors == originalAnchors &&
          document.blocks.size() == originalBlocks,
        "Highlighting must preserve original text and navigation block indices");

  bool wholeController{};

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      if (paragraph->codeGroup == candidateGroup) {
        check(!paragraph->syntaxLanguage.empty(), "Controller region must be accepted as code");

        for (const auto &span : paragraph->spans) {
          if (span.text.find("save") != std::string::npos) {
            wholeController = span.token != reader::CodeToken::NONE;
          }
        }
      }
    }
  }

  check(wholeController, "Controller code after the source TT end must receive lexical presentation");
  checkLink(document, "note", "Note text remains a navigation target.");
}

void expectError(const std::filesystem::path &path, reader::ErrorCode code, reader::Limits limits = {}) {
  try {
    (void)reader::loadBook(path, limits);
  } catch (const reader::ReaderError &error) {
    check(error.code == code, error.what());

    return;
  }

  throw std::runtime_error("Expected ReaderError was not thrown for " + path.string());
}

void xhtmlExpansionBudget(const std::filesystem::path &samples) {
  // Each named nGt reference becomes two three-byte Unicode scalars.
  constexpr std::size_t REFERENCES = 1000;
  constexpr std::size_t DECODED_REFERENCE_BYTES = 6;
  constexpr std::size_t SPINE_DOCUMENTS = 2;
  constexpr auto DECODED_TEXT_BYTES = REFERENCES * DECODED_REFERENCE_BYTES;
  reader::Limits limits;

  limits.maxExpandedBytes = SPINE_DOCUMENTS * DECODED_TEXT_BYTES;

  const auto document = reader::loadBook(samples / "format-xhtml-expansion.epub", limits);

  check(document.blocks.size() == SPINE_DOCUMENTS && blockText(document, 0).size() == DECODED_TEXT_BYTES &&
          blockText(document, 1).size() == DECODED_TEXT_BYTES,
        "XHTML character-reference expansion or exact aggregate budget failed");
  --limits.maxExpandedBytes;
  expectError(samples / "format-xhtml-expansion.epub", reader::ErrorCode::LIMIT_EXCEEDED, limits);

  const auto illustrated = reader::loadBook(samples / "format-xhtml-expansion-image.epub");

  check(illustrated.resources.size() == 1, "Expansion image fixture resource missing");
  limits.maxExpandedBytes =
    DECODED_TEXT_BYTES + std::string_view("tiny.png").size() + illustrated.resources.begin()->second.bytes.size();
  checkPicture(reader::loadBook(samples / "format-xhtml-expansion-image.epub", limits));
  --limits.maxExpandedBytes;
  expectError(samples / "format-xhtml-expansion-image.epub", reader::ErrorCode::LIMIT_EXCEEDED, limits);
}

} // namespace

int main(int argc, char **argv) {
  try {
    const auto samples =
      argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(READER_SOURCE_DIR) / "samples";

    unsigned formattingFailures{};

    for (const auto checkFormatting :
         {anchorStyles, codeFormatting, legacyTeletype, preformattedImage, preformattedTerminalImage, codeMetadata}) {
      try {
        checkFormatting(samples);
      } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        ++formattingFailures;
      }
    }

    check(formattingFailures == 0, "Formatting regressions must pass independently");

    unsigned navigationFailures{};

    for (const auto *name : {"format-note-hash.epub", "format-heading-collision.epub"}) {
      try {
        const auto document = reader::loadBook(samples / name);

        if (std::string_view(name) == "format-note-hash.epub") {
          checkLink(document, "Reserved-name note", "Reserved-name footnote source text.");
        } else {
          checkLink(document, "Collision note", "Authored footnote source text.");
          checkContents(document, 0, "Generated heading", "Generated heading", 0);
        }
      } catch (const std::exception &error) {
        std::cerr << name << ": " << error.what() << '\n';
        ++navigationFailures;
      }
    }

    check(navigationFailures == 0, "Navigation regressions must pass independently");

    const auto reserved = reader::loadBook(samples / "format-note-reserved.epub");
    const auto fb2Collision = reader::loadBook(samples / "format-heading-collision.fb2");

    checkLink(reserved, "Reserved-name note", "Reserved-name footnote source text.");
    checkLink(fb2Collision, "note one", "Footnote source text.");

    for (const auto *name : {"format-original.fb2", "format-original.fb2.zip"}) {
      const auto document = reader::loadBook(samples / name);
      const auto text = textOf(document);

      check(document.title == "Original fixture", "FB2 title must be extracted across XML namespaces");
      check(document.author == "Ada Reader", "FB2 author must be extracted");
      check(text.find("First bold & ") != std::string::npos, "FB2 emphasis and entities must preserve logical text");
      check(text.find("Nested chapter source text.") < text.find("Footnote source text."),
            "FB2 notes must follow the complete main reading stream");
      check(std::get<reader::Paragraph>(document.blocks.front()).heading == 1,
            "FB2 title paragraph must retain heading semantics");
      checkPicture(document);
      checkLink(document, "note one", "Footnote source text.");
      checkContents(document, 0, "First heading", "First heading", 0);
      checkContents(document, 1, "Nested heading", "Nested heading", 1);
    }

    const auto multilineContents = reader::loadBook(samples / "format-fb2-contents-paragraphs.fb2");

    check(multilineContents.contents.size() == 3,
          "Title paragraphs and blank-only titles must not invent separate chapters");
    checkContents(multilineContents, 0, "Test Author — THE BOOK", "Test Author", 0);
    checkContents(multilineContents, 1, "Nested heading — Second line", "Nested heading", 1);
    checkContents(multilineContents, 2, "Unbroken title", "Unbroken title", 0);
    check(multilineContents.contents[0].target == "#multi" && multilineContents.contents[2].target == "#single" &&
            multilineContents.contents[1].target.starts_with("reader:heading:"),
          "Caption separators must preserve authored and generated navigation targets");
    check(blockText(multilineContents, multilineContents.anchors.at("#multi") + 2) == "THE BOOK",
          "Caption joining must leave separate authored title paragraphs unchanged");
    check(multilineContents.blocks.size() == 10 &&
            multilineContents.legacyBlockIndices == std::vector<std::size_t>({0, 2, 3, 4, 5, 6, 7, 8, 9}) &&
            multilineContents.anchors.at("#blank") == 9 && blockText(multilineContents, 9) == "Blank title body.",
          "Contents captions must preserve every source block and legacy position, including blank titles");

    for (const auto *name : {"format-fb2-cover-spacing.fb2", "format-fb2-cover-spacing.fb2.zip"}) {
      const auto document = reader::loadBook(samples / name);

      check(document.blockLayoutVersion == reader::FB2_BLOCK_LAYOUT_VERSION, "FB2 addressing revision missing");
      check(document.blocks.size() == 11, "Cover and all five authored blank rows must survive");
      check(std::get<reader::ImageBlock>(document.blocks.front()).resource == "cover", "Metadata cover must lead");
      check(document.legacyBlockIndices == std::vector<std::size_t>({1, 4, 6, 7, 9}),
            "Legacy FB2 indices must skip inserted cover and blank rows, including notes");
      check(document.anchors.at("#before") == 1 && document.anchors.at("#after") == 4 &&
              document.anchors.at("#note") == 9,
            "Cover insertion must retain exact authored navigation targets");

      for (const auto index : {2, 3, 5, 8, 10}) {
        const auto &paragraph = std::get<reader::Paragraph>(document.blocks[index]);

        check(!paragraph.preformatted && paragraph.spans.empty() && paragraph.codeGroup == 0,
              "An empty-line must retain a normal-paper blank row, not a code background");
      }

      reader::Limits limits;

      limits.maxBlocks = 10;
      expectError(samples / name, reader::ErrorCode::LIMIT_EXCEEDED, limits);
    }

    const auto duplicateCover = reader::loadBook(samples / "format-fb2-cover-duplicate.fb2");

    check(duplicateCover.blocks.size() == 3 && duplicateCover.legacyBlockIndices == std::vector<std::size_t>({0, 2}),
          "A cover already present in the body must not be duplicated");

    const auto missingCover = reader::loadBook(samples / "format-fb2-cover-missing.fb2");

    check(missingCover.blocks.size() == 3 && missingCover.resources.empty() &&
            blockText(missingCover, 0) == "Body remains readable",
          "Missing or external cover metadata must not hide the body or fetch a resource");

    const auto coverOnly = reader::loadBook(samples / "format-fb2-cover-only.fb2");

    check(coverOnly.blocks.size() == 2 && coverOnly.legacyBlockIndices.empty(),
          "A cover-only book must not invent a legacy reading block");

    const auto epub = reader::loadBook(samples / "format-original.epub");
    const auto epubText = textOf(epub);

    check(epubText.find("Spine first") < epubText.find("Spine second"),
          "EPUB follows spine order, not manifest or filename order");
    check(epubText.find("Entity & ") != std::string::npos, "EPUB entities must decode");
    checkPicture(epub);
    checkLink(epub, "EPUB note", "EPUB footnote source text.");
    checkContents(epub, 0, "Original chapter One", "Spine first", 0);
    checkContents(epub, 1, "Original chapter Two", "Spine second", 1);

    const auto ncx = reader::loadBook(samples / "format-ncx.epub");
    const auto headings = reader::loadBook(samples / "format-heading.epub");

    checkContents(ncx, 0, "NCX chapter One", "Spine first", 0);
    checkContents(ncx, 1, "NCX chapter Two", "Spine second", 1);
    checkContents(headings, 0, "Spine first", "Spine first", 0);
    checkContents(headings, 1, "Spine second", "Spine second", 1);

    const auto unicodeFb2 = reader::loadBook(samples / std::filesystem::path(u8"format-кириллица.fb2"));

    checkPicture(unicodeFb2);

    xhtmlSemantics(samples);
    publisherLanguageHints(samples);
    percentFragmentNavigation(samples);
    publisherCodePresentation(samples);
    xhtmlExpansionBudget(samples);

    nativeMobi(samples);

    for (const auto *name : {"format-invalid.fb2", "format-invalid.epub", "format-invalid.mobi"}) {
      expectError(samples / name, reader::ErrorCode::INVALID_DOCUMENT);
    }

    expectError(samples / "unsupported.unknown", reader::ErrorCode::UNSUPPORTED_FORMAT);
    expectError(samples / "format-drm.mobi", reader::ErrorCode::UNSUPPORTED_DRM);

    expectError(samples / "format-drm.epub", reader::ErrorCode::UNSUPPORTED_DRM);
    expectError(samples / "format-traversal.epub", reader::ErrorCode::INVALID_DOCUMENT);
    expectError(samples / "format-percent-unsafe.epub", reader::ErrorCode::INVALID_DOCUMENT);
    expectError(samples / "format-percent-path-unsafe.epub", reader::ErrorCode::INVALID_DOCUMENT);
    expectError(samples / "format-remote.epub", reader::ErrorCode::INVALID_DOCUMENT);

    reader::Limits limits;

    limits.maxFileBytes = 16;
    expectError(samples / "format-original.fb2", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxExpandedBytes = 16;
    expectError(samples / "format-original.epub", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxImageBytes = 8;
    expectError(samples / "format-original.fb2", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    expectError(samples / "format-original.epub", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    expectError(samples / "format-original.mobi", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxBlocks = 1;
    expectError(samples / "format-original.fb2", reader::ErrorCode::LIMIT_EXCEEDED, limits);

    std::cout << "Format fixtures, pictures, spine order, malformed content, DRM and limits passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Format test failure: " << error.what() << '\n';

    return 1;
  }
}
