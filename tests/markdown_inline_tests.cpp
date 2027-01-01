// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "markdown_events.hpp"
#include "parse_budget.hpp"

#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace reader;
using namespace reader::formats;
using namespace reader::formats::markdown;

void check(bool value, std::string_view message) {
  if (!value) {
    throw std::runtime_error(std::string(message));
  }
}

struct Recorder final : Sink {
  std::string result;
  std::vector<SpanKind> stack;

  void enterBlock(BlockKind, const BlockInfo &) override {
    throw std::logic_error("Unexpected inline block");
  }

  void leaveBlock(BlockKind) override {
    throw std::logic_error("Unexpected inline block");
  }

  void sourceOffset(std::size_t) override {
  }

  void enterSpan(SpanKind kind, const SpanInfo &info) override {
    stack.push_back(kind);

    switch (kind) {
    case SpanKind::EMPHASIS:
      result += "<i>";
      break;
    case SpanKind::STRONG:
      result += "<b>";
      break;
    case SpanKind::CODE:
      result += "<code>";
      break;
    case SpanKind::IMAGE:
    case SpanKind::LINK:
      result += kind == SpanKind::IMAGE ? "<img " : "<a ";
      if (info.literalDestination) {
        result += "raw:";
      }
      result.append(info.destination);
      result += ">";
      break;
    case SpanKind::FOOTNOTE_REFERENCE:
      result += "<note " + std::to_string(info.noteId) + ">";
      break;
    }
  }

  void leaveSpan(SpanKind kind) override {
    check(!stack.empty() && stack.back() == kind, "Unbalanced inline events");
    stack.pop_back();
    result += "</>";
  }

  void textPart(TextKind kind, std::string_view text) override {
    if (kind == TextKind::SOFT_BREAK) {
      result += " ";
    } else if (kind == TextKind::HARD_BREAK) {
      result += "|";
    } else if (kind == TextKind::ENTITY) {
      result += "entity:";
    }

    result.append(text);
  }
};

void expect(std::string_view source, std::string_view expected) {
  const LinkReferences links{{"label", {"dest"}}, {"strasse", {"road"}}};
  ParseBudget budget(source.size() * 64 + 1024, "inline work");
  Recorder recorder;
  const auto note = [](std::string_view label) -> std::optional<FootnoteReference> {
    if (label == "n") {
      return FootnoteReference{7, 1};
    }

    return {};
  };

  parseInline(source, recorder, {links, note, budget});
  if (recorder.result != expected) {
    throw std::runtime_error(std::string(source) + " produced " + recorder.result);
  }
  check(recorder.stack.empty(), "Unclosed inline event");
}

void sourceOffsets() {
  const LinkReferences links;
  ParseBudget budget(4096, "inline work");
  Recorder recorder;
  std::vector<std::size_t> offsets;
  InlineContext context{links, {}, budget};
  context.sourceOffset = [&](std::size_t value) {
    offsets.push_back(value);
  };
  constexpr std::string_view input = "**one**  \n[second](uri)![alt](im)*after*";
  parseInline(input, recorder, context);
  check(offsets == std::vector<std::size_t>{input.find("one"), input.find("second"), input.find("after")},
        "Original offsets survive hard breaks, inline markup and image boundaries");
}

void limits(std::size_t work, unsigned nesting, std::size_t scratch) {
  const LinkReferences links;
  ParseBudget budget(work, "inline work");
  Recorder recorder;

  try {
    parseInline("***bold***", recorder, {links, {}, budget, nesting, scratch});
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::LIMIT_EXCEEDED, "Wrong failure category");

    return;
  }

  throw std::runtime_error("Missing inline limit failure");
}
} // namespace

int main() {
  try {
    expect("***bold***", "<i><b>bold</></>");
    expect("a_b_c *left **center** right*", "a_b_c <i>left <b>center</> right</>");
    expect("a**b*c**d", "a<b>b*c</>d");
    expect("a\nb  \nc\\\nd", "a b|c|d");
    expect(R"(\*literal\* \&amp; &copy;)", "*literal* &amp; entity:&copy;");
    expect("[a *link*](a(b)c 'ignored')", "<a a(b)c>a <i>link</></>");
    expect("[outer [inner](i)](o)", "[outer <a i>inner</>](o)");
    expect("![x](<a b>)", "<img a b>x</>");
    expect("[LABEL][] [x][Straße] [label] [^n] [^missing]",
           "<a dest>LABEL</> <a road>x</> <a dest>label</> <note 7></> [^missing]");
    expect("<https://example.org> <me@example.org>",
           "<a raw:https://example.org>https://example.org</> <a raw:mailto:me@example.org>me@example.org</>");
    expect("`ticks` *x\n y* `ticks`", "<code>ticks</> <i>x y</> <code>ticks</>");
    expect("`` a ` b `` `*literal*`", "<code>a ` b</> <code>*literal*</>");
    expect("`a\nb` ``unterminated", "<code>a b</> ``unterminated");
    expect("&#1234567; &#x123456; &#87654321; &#x1234567;",
           "entity:&#1234567; entity:&#x123456; &#87654321; &#x1234567;");
    expect(R"(<https://example.org/\*&amp;>)", R"(<a raw:https://example.org/\*&amp;>https://example.org/\*&amp;</>)");
    expect("«_текст_»", "«<i>текст</>»");
    check(normalizeReferenceLabel("  СПИСОК \n\t Straße ") == "список strasse", "Unicode reference normalization");
    std::string unmatched;
    for (int i = 1; i < 120; ++i) {
      unmatched.append(i, '\x60');
      unmatched += " _word word* ";
    }
    expect(unmatched, unmatched);
    sourceOffsets();
    limits(1, 10, 4096);
    limits(1000, 1, 4096);
    limits(1000, 10, 1);
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
