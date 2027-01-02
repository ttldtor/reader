// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/formats/internal.hpp"
#include "../src/formats/markdown.hpp"

#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace reader;

// Compare the Reader model with the previous implementation. No HTML renderer,
// filesystem access or external resource resolution is involved.
std::string snapshot(std::string_view input) {
  auto document = formats::loadMarkdown(input, {});

  formats::resolveBookLinks(document);
  formats::retainResolvedContents(document);
  std::ostringstream result;

  for (const auto &block : document.blocks) {
    if (const auto *p = std::get_if<Paragraph>(&block)) {
      result << "P(" << p->heading << ',' << p->quoteDepth << ',' << p->listIndent << ',' << std::quoted(p->listMarker)
             << ',' << p->preformatted << ',' << p->codeGroup << ',' << std::quoted(p->codeLanguage) << ','
             << p->geometry.spaceBefore << ',' << p->geometry.spaceAfter << ')';

      for (const auto &span : p->spans) {
        result << '[' << span.bold << span.italic << span.underline << span.code << std::quoted(span.link)
               << std::quoted(span.text) << ']';
      }
    } else {
      const auto &image = std::get<ImageBlock>(block);

      result << "I(" << std::quoted(image.resource) << ',' << std::quoted(image.alternative) << ')';
    }
  }

  for (const auto &entry : document.contents) {
    result << "T(" << entry.depth << ',' << std::quoted(entry.title) << ',' << std::quoted(entry.target) << ')';
  }

  const std::map<std::string, std::size_t> anchors(document.anchors.begin(), document.anchors.end());

  for (const auto &[name, index] : anchors) {
    result << "A(" << std::quoted(name) << ',' << index << ')';
  }

  return result.str();
}

struct Example {
  unsigned number;
  std::string_view markdown;
  std::string_view expected;
};

constexpr Example EXAMPLES[] = {
#include "fixtures/commonmark_0_31_2.inc"
};
static_assert(std::size(EXAMPLES) == 652);

void extensions() {
  // Exercise the structures that distinguish technical manuals from isolated
  // CommonMark examples. Check canonical ranges independently of the snapshot.
  for (const auto &prefix : {"", "> ", "- "}) {
    for (const auto *body : {"one \\| two", "\x60one|two\x60", "[text](url \"one|two\")"}) {
      const std::string continuation = prefix == std::string_view("- ") ? "  " : prefix;
      const auto input = std::string(prefix) + "| Name | Value |\n" + continuation + "| :-- | --: |\n" +
                         continuation + "| " + body + " | tail |\n";
      const auto doc = formats::loadMarkdown(input, {});
      const auto &row = std::get<Paragraph>(doc.blocks.at(1));
      std::string text;

      for (const auto &span : row.spans) {
        text += span.text;
      }

      if (row.tableCells.size() != 2 || row.tableCells.back().alignment != Alignment::RIGHT ||
          text.substr(row.tableCells.back().begin) != "tail" || row.tableCells.back().end != text.size()) {
        throw std::runtime_error("Table cell boundaries changed for " + input);
      }
    }
  }

  for (const auto *label : {"note", "примечание", "日本語"}) {
    for (const auto *indent : {"", " ", "  ", "   ", "    ", "\t"}) {
      const auto ref = std::string("[^") + label + "]";
      const auto input = "Text" + ref + " again" + ref + "\n\n" + ref + ": First\n" + indent + "Second\n\nEnd\n";
      const auto doc = formats::loadMarkdown(input, {});

      if (doc.blocks.size() != 3 || doc.anchors.at("reader:markdown:note:1") != 2 ||
          doc.anchors.at("reader:markdown:ref:1:2") != 0) {
        throw std::runtime_error("Footnote order or backlinks changed for " + input);
      }
    }
  }

  for (const auto marker : {"[ ]", "[x]", "[X]"}) {
    for (const auto prefix : {"- ", "1. "}) {
      const auto input = std::string(prefix) + marker + " review\n";
      const auto doc = formats::loadMarkdown(input, {});
      const auto &item = std::get<Paragraph>(doc.blocks.at(0));

      if (!item.listMarker.ends_with(marker[1] == ' ' ? "[ ] " : "[x] ") ||
          item.sourceByteOffset != input.find("review")) {
        throw std::runtime_error("Task marker or position changed for " + input);
      }
    }
  }
}
} // namespace

int main() {
  unsigned number{};

  try {
    for (const auto &example : EXAMPLES) {
      ++number;
      const auto actual = snapshot(example.markdown);

      if (number != example.number || actual != example.expected) {
        std::cerr << "Reader model changed at CommonMark example " << number << "\nExpected " << example.expected
                  << "\nActual " << actual << '\n';

        return 1;
      }
    }

    extensions();
  } catch (const std::exception &error) {
    std::cerr << "Markdown corpus, example " << number << ": " << error.what() << '\n';

    return 1;
  }

  return 0;
}
