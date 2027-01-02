// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "markdown.hpp"
#include "internal.hpp"
#include "xhtml_entities.h"

#include "markdown_events.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <new>
#include <unordered_map>
#include <utility>

namespace reader::formats {
namespace {
using markdown::BlockInfo;
using markdown::BlockKind;
using markdown::SpanInfo;
using markdown::SpanKind;
using markdown::TextKind;

constexpr unsigned MAX_MARKDOWN_NESTING = 256;
constexpr std::size_t MAX_MARKDOWN_SOURCE_BYTES = std::numeric_limits<std::uint32_t>::max();
constexpr std::size_t MAX_CODE_LANGUAGE_BYTES = 128;
constexpr double BLOCK_GAP_ROWS = 1;

[[noreturn]] void limitExceeded(std::string_view what) {
  throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::string(what));
}

bool asciiSpace(unsigned char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f';
}

struct Budget {
  std::size_t used{};
  std::size_t maximum{};

  void charge(std::size_t count) {
    if (count > maximum - used) {
      limitExceeded("Markdown output exceeds the expanded-content limit");
    }

    used += count;
  }

  void append(std::string &destination, std::string_view text) {
    charge(text.size());
    destination.append(text);
  }
};

// Decode each original entity token exactly once. Code and decoded output
// are never rescanned for entities.
template <class Sink> void decodePiece(TextKind type, std::string_view text, Sink &&sink) {
  if (type == TextKind::NULL_CHARACTER) {
    sink("\xef\xbf\xbd");

    return;
  }

  if (type != TextKind::ENTITY || text.size() < 3) {
    sink(text);

    return;
  }

  const auto reference = text.substr(1, text.size() - 2);

  if (!reference.starts_with('#')) {
    std::size_t size{};
    const auto *decoded = readerXhtmlEntity(reference.data(), reference.size(), &size);

    sink(decoded ? std::string_view(decoded, size) : text);

    return;
  }

  auto digits = reference.substr(1);
  const unsigned radix = digits.starts_with('x') || digits.starts_with('X') ? 16 : 10;

  if (radix == 16) {
    digits.remove_prefix(1);
  }

  if (digits.size() > (radix == 16 ? 6 : 7)) {
    sink(text);

    return;
  }

  std::uint32_t value{};
  bool valid = !digits.empty();

  for (const auto ch : digits) {
    const auto digit = ch >= '0' && ch <= '9'   ? ch - '0'
                       : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                       : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
                                                : -1;

    if (digit < 0 || static_cast<unsigned>(digit) >= radix ||
        value > (0x10ffffu - static_cast<unsigned>(digit)) / radix) {
      valid = false;

      break;
    }

    value = value * radix + static_cast<unsigned>(digit);
  }

  if (!valid || value == 0 || (value >= 0xd800 && value <= 0xdfff)) {
    value = 0xfffd;
  }

  char bytes[4];
  std::size_t count{};

  if (value < 0x80) {
    bytes[count++] = static_cast<char>(value);
  } else if (value < 0x800) {
    bytes[count++] = static_cast<char>(0xc0 | (value >> 6));
    bytes[count++] = static_cast<char>(0x80 | (value & 0x3f));
  } else if (value < 0x10000) {
    bytes[count++] = static_cast<char>(0xe0 | (value >> 12));
    bytes[count++] = static_cast<char>(0x80 | ((value >> 6) & 0x3f));
    bytes[count++] = static_cast<char>(0x80 | (value & 0x3f));
  } else {
    bytes[count++] = static_cast<char>(0xf0 | (value >> 18));
    bytes[count++] = static_cast<char>(0x80 | ((value >> 12) & 0x3f));
    bytes[count++] = static_cast<char>(0x80 | ((value >> 6) & 0x3f));
    bytes[count++] = static_cast<char>(0x80 | (value & 0x3f));
  }

  sink(std::string_view(bytes, count));
}

struct List {
  bool ordered{};
  std::uint64_t next{1};
  bool tight{};
  bool firstItem{true};
};

struct ListItem {
  unsigned indent{};
  std::string marker;
  unsigned markerOffset{};
  bool loose{};
  bool spaceBefore{};
  bool emitted{};
};

struct Image {
  std::string uri;
  std::string alternative;
};

class Markdown final : public markdown::Sink {
public:
  explicit Markdown(const Limits &limits) : limits(limits), budget{0, limits.maxExpandedBytes} {
  }

  Document document;

  void enterBlock(BlockKind type, const BlockInfo &detail) override {
    enterNesting();
    hardBreakContinuation = false;

    switch (type) {
    case BlockKind::QUOTE:
      flush();
      budget.charge(sizeof(unsigned));
      quoteIndents.push_back(items.empty() ? 0 : items.back().indent);
      ++quotes;
      containerGapPending = containerGapPending || items.empty();

      break;
    case BlockKind::UNORDERED_LIST:
    case BlockKind::ORDERED_LIST:
      finishPendingItem();
      flush();
      containerGapPending = containerGapPending || items.empty();
      lists.push_back({type == BlockKind::ORDERED_LIST, detail.start, detail.tight});

      break;
    case BlockKind::ITEM:
      flush();
      beginItem(detail);

      break;
    case BlockKind::HEADING:
      flush();
      heading = detail.level;
      headingStart = document.blocks.size();
      headingTitle.clear();

      break;
    case BlockKind::CODE:
      flush();
      beginCode(detail);

      break;
    case BlockKind::THEMATIC_BREAK:
      flush();
      text("---", false);
      flush();

      break;
    case BlockKind::TABLE:
      flush();
      tableGroup = ++tableGroups;
      tableStart = document.blocks.size();

      break;
    case BlockKind::PARAGRAPH:
      if (notePrefixPending) {
        notePrefixPending = false;

        break;
      }

      [[fallthrough]];
    case BlockKind::ROW:
      flush();

      break;
    case BlockKind::HEADER_CELL:
    case BlockKind::CELL:
      beginCell(type == BlockKind::HEADER_CELL, detail);

      break;
    case BlockKind::FOOTNOTE:
      flush();
      beginNote(detail);

      break;
    default:
      break;
    }
  }

  void leaveBlock(BlockKind type) override {
    switch (type) {
    case BlockKind::HEADING:
      finishHeading();
      heading = 0;

      break;
    case BlockKind::CODE:
      flush(true);
      blockCode = false;
      language.clear();
      group = 0;

      break;
    case BlockKind::ITEM:
      finishPendingItem();
      flush();
      items.pop_back();

      break;
    case BlockKind::UNORDERED_LIST:
    case BlockKind::ORDERED_LIST:
      flush();
      containerGapPending = containerGapPending || lists.size() == 1;
      lists.pop_back();

      break;
    case BlockKind::QUOTE:
      flush();
      --quotes;
      quoteIndents.pop_back();
      containerGapPending = containerGapPending || items.empty();

      break;
    case BlockKind::PARAGRAPH:
      if (noteId != 0) {
        break;
      }

      [[fallthrough]];
    case BlockKind::ROW:
    case BlockKind::DOCUMENT:
      flush();

      break;
    case BlockKind::HEADER_CELL:
    case BlockKind::CELL:
      current.tableCells.back().end = tableBytes;
      pendingSpace = false;
      tableHeader = false;

      break;
    case BlockKind::TABLE:
      flush();
      finishTable();
      tableGroup = 0;

      break;
    case BlockKind::FOOTNOTE:
      finishNote();

      break;
    default:
      break;
    }

    --nesting;
  }

  void enterSpan(SpanKind type, const SpanInfo &detail) override {
    enterNesting();

    switch (type) {
    case SpanKind::EMPHASIS:
      ++italic;

      break;
    case SpanKind::STRONG:
      ++bold;

      break;
    case SpanKind::CODE:
      ++inlineCode;

      break;
    case SpanKind::LINK: {
      std::string href;

      if (detail.literalDestination) {
        budget.append(href, detail.destination);
      } else {
        href = attribute(detail.destination);
      }

      if (href.starts_with('#')) {
        href = internalTarget({}, href);
      }

      links.push_back(std::move(href));

      break;
    }
    case SpanKind::IMAGE: {
      if (images.empty() && tableGroup == 0) {
        finishPendingItem();
        flush();
      }

      auto uri = attribute(detail.destination);

      images.push_back({std::move(uri), {}});

      break;
    }
    case SpanKind::FOOTNOTE_REFERENCE:
      reference(detail);

      break;
    default:
      break;
    }
  }

  void leaveSpan(SpanKind type) override {
    switch (type) {
    case SpanKind::EMPHASIS:
      --italic;

      break;
    case SpanKind::STRONG:
      --bold;

      break;
    case SpanKind::CODE:
      --inlineCode;

      break;
    case SpanKind::LINK:
      links.pop_back();

      break;
    case SpanKind::IMAGE:
      finishImage();

      break;
    default:
      break;
    }

    --nesting;
  }

  void textPart(TextKind type, std::string_view value) override {
    if (type == TextKind::SOFT_BREAK) {
      text(" ", false);
    } else if (type == TextKind::HARD_BREAK) {
      if (!images.empty()) {
        text(" ", false);
      } else {
        // The model has no inline line-break node. A hard break becomes an
        // ordinary paragraph boundary instead of making prose preformatted.
        if (heading != 0) {
          budget.append(headingTitle, " ");
        }

        ensureParagraph();
        flush(true);
        hardBreakContinuation = true;
      }
    } else {
      decodePiece(type, value, [&](std::string_view decoded) {
        text(decoded, type == TextKind::CODE || blockCode || inlineCode != 0);
      });
    }
  }

  void sourceOffset(std::size_t offset) override {
    // A table renders the alternative inline. A standalone illustration
    // must not lend its label's position to the following paragraph.
    if (!images.empty() && !tableGroup) {
      return;
    }
    pendingSourceOffset = offset;

    if (active && !current.sourceByteOffset) {
      current.sourceByteOffset = offset;
    }
  }

private:
  std::optional<std::size_t> pendingSourceOffset;
  const Limits &limits;
  Budget budget;
  Paragraph current;
  std::size_t paragraphBytes{};
  std::size_t tableBytes{};
  bool active{};
  bool pendingSpace{};
  bool hardBreakContinuation{};
  bool inlineImageContinuation{};
  bool containerGapPending{};
  unsigned nesting{};
  unsigned quotes{};
  std::vector<unsigned> quoteIndents;
  unsigned heading{};
  unsigned bold{};
  unsigned italic{};
  unsigned inlineCode{};
  bool tableHeader{};
  bool blockCode{};
  std::size_t tableGroup{};
  std::size_t tableGroups{};
  std::size_t tableStart{};
  std::size_t tableCellCount{};
  std::size_t codeGroups{};
  std::size_t group{};
  std::string language;
  std::vector<List> lists;
  std::vector<std::string> links;
  std::vector<Image> images;
  std::vector<ListItem> items;
  std::string headingTitle;
  std::size_t headingStart{};
  std::unordered_map<std::string, std::size_t> slugCounts;
  unsigned noteId{};
  unsigned noteReferences{};
  bool notePrefixPending{};

  void enterNesting() {
    if (nesting >= MAX_MARKDOWN_NESTING) {
      limitExceeded("Markdown nesting exceeds the supported limit");
    }

    ++nesting;
  }

  std::string attribute(std::string_view value, std::size_t maximum = std::numeric_limits<std::size_t>::max()) {
    std::string result;
    auto append = [&](std::string_view part) {
      if (part.size() > maximum - result.size()) {
        limitExceeded("Markdown attribute exceeds the supported limit");
      }

      budget.append(result, part);
    };

    for (std::size_t index = 0; index < value.size();) {
      const auto ch = static_cast<unsigned char>(value[index]);

      if (ch == 0) {
        decodePiece(TextKind::NULL_CHARACTER, value.substr(index++, 1), append);
      } else if (ch == '\\' && index + 1 < value.size() &&
                 ((value[index + 1] >= '!' && value[index + 1] <= '/') ||
                  (value[index + 1] >= ':' && value[index + 1] <= '@') ||
                  (value[index + 1] >= '[' && value[index + 1] <= '^') ||
                  (value[index + 1] >= '{' && value[index + 1] <= '~') || value[index + 1] == '_')) {
        append(value.substr(index + 1, 1));
        index += 2;
      } else if (ch == '&') {
        constexpr std::size_t MAX_ENTITY_TOKEN_BYTES = 64;
        const auto candidate = value.substr(index, MAX_ENTITY_TOKEN_BYTES);
        const auto end = candidate.find(';');

        if (end != std::string_view::npos) {
          decodePiece(TextKind::ENTITY, candidate.substr(0, end + 1), append);
          index += end + 1;
        } else {
          append(value.substr(index++, 1));
        }
      } else {
        const auto end = value.find_first_of(std::string_view("&\\\0", 3), index);
        const auto length = end == std::string_view::npos ? value.size() - index : end - index;
        const auto run = value.substr(index, length == 0 ? 1 : length);

        append(run);
        index += run.size();
      }
    }

    return result;
  }

  void checkBlock() const {
    if (document.blocks.size() >= limits.maxBlocks) {
      limitExceeded("Markdown blocks exceed the configured limit");
    }
  }

  void anchor(std::string target, std::size_t block) {
    if (document.anchors.contains(target)) {
      return;
    }

    if (document.anchors.size() >= limits.maxBlocks) {
      limitExceeded("Markdown anchors exceed the configured limit");
    }

    budget.charge(target.size());
    document.anchors.emplace(std::move(target), block);
  }

  void ensureParagraph() {
    if (active) {
      return;
    }

    checkBlock();
    current.sourceByteOffset = pendingSourceOffset;
    active = true;
    current.heading = heading;
    current.preformatted = blockCode;
    current.codeGroup = group;
    budget.charge(language.size());
    current.codeLanguage = language;

    current.quoteDepth = quotes;
    budget.charge(quoteIndents.size() * sizeof(unsigned));
    current.quoteIndents = quoteIndents;
    current.tableGroup = tableGroup;

    if (!items.empty()) {
      auto &item = items.back();

      current.listIndent = item.indent;
      current.listMarkerOffset = item.markerOffset;
      current.listMarker = std::move(item.marker);
      current.geometry.spaceBefore = !hardBreakContinuation && (item.emitted ? item.loose : item.spaceBefore) ? 1 : 0;
      item.marker.clear();
      item.emitted = true;
    }

    applyBlockPresentation(hardBreakContinuation);
    containerGapPending = false;
    hardBreakContinuation = false;
  }

  void applyBlockPresentation(bool hardBreak) {
    auto *previous = document.blocks.empty() ? nullptr : std::get_if<Paragraph>(&document.blocks.back());

    if (current.heading) {
      current.alignment =
        current.heading == 1 && !current.quoteDepth && !current.listIndent ? Alignment::CENTER : Alignment::LEFT;
      current.geometry.spaceBefore = document.blocks.empty() ? 0 : BLOCK_GAP_ROWS;
      current.geometry.spaceAfter = BLOCK_GAP_ROWS;
    } else {
      const bool quoteParagraph = !hardBreak && current.quoteDepth && previous && previous->quoteDepth &&
                                  current.listMarker.empty() && !current.tableGroup && !previous->tableGroup;

      const bool startsTable = current.tableGroup && (!previous || current.tableGroup != previous->tableGroup);
      const bool followsTable = previous && previous->tableGroup && current.tableGroup != previous->tableGroup;
      const bool followsImage = !inlineImageContinuation && !document.blocks.empty() &&
                                std::holds_alternative<ImageBlock>(document.blocks.back());

      if (!document.blocks.empty() &&
          (containerGapPending || quoteParagraph || startsTable || followsTable || followsImage)) {
        current.geometry.spaceBefore = BLOCK_GAP_ROWS;
      }

      if (current.tableGroup && previous && current.tableGroup == previous->tableGroup) {
        current.geometry.spaceBefore = 0;
      }
    }

    const auto sharedQuotes = previous ? std::min(current.quoteDepth, previous->quoteDepth) : 0;
    const bool startsQuote = previous && current.quoteDepth &&
                             (current.quoteDepth > previous->quoteDepth ||
                              !std::equal(current.quoteIndents.begin(), current.quoteIndents.begin() + sharedQuotes,
                                          previous->quoteIndents.begin()));

    // A newly entered quote starts on its text row. The preceding block owns
    // the separator, keeping only already-open outer guides above a nested quote.
    if (startsQuote && current.geometry.spaceBefore > 0) {
      previous->geometry.spaceAfter = std::max(previous->geometry.spaceAfter, current.geometry.spaceBefore);
      current.geometry.spaceBefore = 0;
    }

    // Adjacent blocks share one separator rather than stacking their requests.
    if (previous && previous->geometry.spaceAfter >= current.geometry.spaceBefore) {
      current.geometry.spaceBefore = 0;
    }
  }

  void appendRun(std::string_view value, std::string_view explicitLink = {}) {
    if (value.empty()) {
      return;
    }

    if (value.size() > limits.maxTextParagraphBytes - paragraphBytes) {
      limitExceeded("Markdown paragraph exceeds the configured limit");
    }

    const auto link = !explicitLink.empty() ? explicitLink : links.empty() ? std::string_view{} : links.back();
    const bool strong = bold != 0 || tableHeader;
    const bool code = blockCode || inlineCode != 0;
    const bool same = !current.spans.empty() && current.spans.back().bold == strong &&
                      current.spans.back().italic == (italic != 0) && current.spans.back().code == code &&
                      current.spans.back().link == link;

    if (!same) {
      budget.charge(link.size());

      Span span;

      span.bold = strong;
      span.italic = italic != 0;
      span.code = code;
      span.underline = !link.empty();
      span.link = link;
      current.spans.push_back(std::move(span));
    }

    budget.append(current.spans.back().text, value);
    paragraphBytes += value.size();

    if (tableGroup != 0) {
      tableBytes += value.size();

      // sanitizeText replaces each two-byte C1 control with one space. Other
      // sanitization substitutions preserve byte length. Keep cell ranges in
      // the same canonical coordinate system used by layout and search.
      for (std::size_t index = 0; index + 1 < value.size(); ++index) {
        if (static_cast<unsigned char>(value[index]) == 0xc2 && static_cast<unsigned char>(value[index + 1]) >= 0x80 &&
            static_cast<unsigned char>(value[index + 1]) <= 0x9f) {
          --tableBytes;
          ++index;
        }
      }
    }

    if (heading != 0) {
      budget.append(headingTitle, value);
    }
  }

  void text(std::string_view value, bool literal) {
    if (!images.empty()) {
      auto &alternative = images.back().alternative;

      if (alternative.size() > limits.maxTextParagraphBytes ||
          value.size() > limits.maxTextParagraphBytes - alternative.size()) {
        limitExceeded("Markdown image alternative exceeds the paragraph limit");
      }

      budget.append(alternative, value);

      return;
    }

    ensureParagraph();

    if (literal) {
      if (pendingSpace) {
        appendRun(" ");
        pendingSpace = false;
      }

      appendRun(value);

      return;
    }

    std::size_t offset{};

    while (offset < value.size()) {
      if (asciiSpace(static_cast<unsigned char>(value[offset]))) {
        pendingSpace = paragraphBytes != 0;
        ++offset;

        continue;
      }

      const auto start = offset;

      // Keep ordinary single spaces in the same run. Only whitespace that
      // needs collapsing or touches a span boundary requires separate handling.
      while (offset < value.size()) {
        const auto ch = static_cast<unsigned char>(value[offset]);

        if (asciiSpace(ch) && !(ch == ' ' && offset + 1 < value.size() &&
                                !asciiSpace(static_cast<unsigned char>(value[offset + 1])))) {
          break;
        }

        ++offset;
      }

      if (pendingSpace) {
        appendRun(" ");
        pendingSpace = false;
      }

      appendRun(value.substr(start, offset - start));
    }
  }

  void flush(bool force = false) {
    if (active && (force || !current.spans.empty() || !current.listMarker.empty() || !current.tableCells.empty())) {
      checkBlock();
      document.blocks.emplace_back(std::move(current));
    }

    current = {};
    paragraphBytes = 0;
    tableBytes = 0;
    pendingSpace = false;
    pendingSourceOffset.reset();
    inlineImageContinuation = false;
    active = false;
  }

  void beginCode(const BlockInfo &detail) {
    blockCode = true;

    if (codeGroups >= limits.maxBlocks) {
      limitExceeded("Markdown code regions exceed the configured limit");
    }

    group = ++codeGroups;
    language = attribute(detail.language, MAX_CODE_LANGUAGE_BYTES);

    if (language.size() > MAX_CODE_LANGUAGE_BYTES) {
      limitExceeded("Markdown code language exceeds the supported limit");
    }

    ensureParagraph();
  }

  void finishTable() {
    constexpr std::size_t MAX_PREFERRED_CELLS = 32;
    std::vector<unsigned> widths;

    for (auto block = tableStart; block < document.blocks.size(); ++block) {
      const auto &paragraph = std::get<Paragraph>(document.blocks[block]);

      if (widths.size() < paragraph.tableCells.size()) {
        budget.charge((paragraph.tableCells.size() - widths.size()) * sizeof(unsigned));
        widths.resize(paragraph.tableCells.size(), 1);
      }

      for (std::size_t column = 0; column < paragraph.tableCells.size(); ++column) {
        const auto &cell = paragraph.tableCells[column];
        const auto hint = static_cast<unsigned>(std::min(MAX_PREFERRED_CELLS, cell.end - cell.begin));

        widths[column] = std::max(widths[column], hint);
      }
    }

    for (auto block = tableStart; block < document.blocks.size(); ++block) {
      auto &paragraph = std::get<Paragraph>(document.blocks[block]);

      for (std::size_t column = 0; column < paragraph.tableCells.size(); ++column) {
        paragraph.tableCells[column].preferredCells = widths[column];
      }
    }
  }

  void beginCell(bool header, const BlockInfo &detail) {
    if (tableCellCount >= limits.maxBlocks) {
      limitExceeded("Markdown table cells exceed the configured block limit");
    }

    budget.charge(sizeof(TableCell));
    ++tableCellCount;
    ensureParagraph();
    tableHeader = header;
    current.tableHeader = header;
    pendingSpace = false;

    if (!current.tableCells.empty()) {
      appendRun(" | ");
    }

    const auto alignment = detail.alignment;

    current.tableCells.push_back({tableBytes, tableBytes, alignment});
  }

  void beginItem(const BlockInfo &detail) {
    std::string marker;

    if (!lists.empty() && lists.back().ordered) {
      marker = std::to_string(lists.back().next++) + ". ";
    } else {
      marker = "- ";
    }

    if (detail.task) {
      marker += detail.taskMark == ' ' ? "[ ] " : "[x] ";
    }

    auto &list = lists.back();
    const auto parentIndent = items.empty() ? 0 : items.back().indent;
    const auto indent = parentIndent + static_cast<unsigned>(marker.size());
    const auto markerOffset = parentIndent + quotes * 2;
    const bool followsLooseParent = list.firstItem && !items.empty() && items.back().loose && items.back().emitted;
    const bool spaceBefore = (!list.tight && !list.firstItem) || followsLooseParent;

    budget.charge(marker.size());
    items.push_back({indent, std::move(marker), markerOffset, !list.tight, spaceBefore});
    list.firstItem = false;
  }

  void finishPendingItem() {
    if (!items.empty() && !items.back().marker.empty()) {
      ensureParagraph();
    }
  }

  void finishImage() {
    auto image = std::move(images.back());

    images.pop_back();

    if (!images.empty()) {
      auto &parent = images.back().alternative;

      if (image.alternative.size() > limits.maxTextParagraphBytes - parent.size()) {
        limitExceeded("Markdown image alternative exceeds the paragraph limit");
      }

      budget.append(parent, image.alternative);

      return;
    }

    if (tableGroup != 0) {
      text(image.alternative, false);

      return;
    }

    checkBlock();

    if (heading != 0) {
      budget.append(headingTitle, image.alternative);
    }

    if (!document.blocks.empty()) {
      if (auto *previous = std::get_if<Paragraph>(&document.blocks.back())) {
        previous->geometry.spaceAfter = std::max(previous->geometry.spaceAfter, BLOCK_GAP_ROWS);
      }
    }

    document.blocks.emplace_back(ImageBlock{std::move(image.uri), std::move(image.alternative)});
    // The following text in the same authored paragraph continues the line.
    // Leaving the paragraph restores the separator for a standalone image.
    inlineImageContinuation = true;
  }

  std::string headingSlug() {
    std::string slug;
    bool separator{};

    for (const unsigned char ch : headingTitle) {
      if (asciiSpace(ch)) {
        separator = !slug.empty();

        continue;
      }

      if (ch < 128 && !((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' ||
                        ch == '-')) {
        continue;
      }

      if (separator) {
        budget.append(slug, "-");
        separator = false;
      }

      const char normalized = ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 'a' - 'A') : static_cast<char>(ch);

      budget.append(slug, std::string_view(&normalized, 1));
    }

    if (slug.empty()) {
      budget.append(slug, "heading");
    }

    return slug;
  }

  void finishHeading() {
    ensureParagraph();
    flush(true);

    if (document.contents.size() >= limits.maxBlocks) {
      limitExceeded("Markdown contents exceed the configured limit");
    }

    // Generated targets cannot collide with authored #fragments. Slug aliases
    // lowercase ASCII only, preserve Unicode bytes, and number duplicates.
    auto target = "reader:markdown:heading:" + std::to_string(document.contents.size());

    anchor(target, headingStart);

    auto slug = headingSlug();
    auto entry = slugCounts.find(slug);

    if (entry == slugCounts.end()) {
      budget.charge(slug.size());
      entry = slugCounts.emplace(slug, 0).first;
    }

    budget.charge(1);
    budget.charge(slug.size());

    auto alias = "#" + slug;

    while (document.anchors.contains(alias)) {
      if (entry->second == std::numeric_limits<std::size_t>::max()) {
        limitExceeded("Markdown heading identities exhausted");
      }

      budget.charge(slug.size());
      budget.charge(2 + std::numeric_limits<std::size_t>::digits10 + 1);
      alias = "#" + slug + "-" + std::to_string(++entry->second);
    }

    anchor(std::move(alias), headingStart);
    budget.charge(target.size());
    document.contents.push_back({std::move(headingTitle), std::move(target), heading - 1});
    headingTitle.clear();
  }

  static std::string noteTarget(unsigned id) {
    return "reader:markdown:note:" + std::to_string(id);
  }

  static std::string referenceTarget(unsigned id, unsigned reference) {
    return "reader:markdown:ref:" + std::to_string(id) + ":" + std::to_string(reference);
  }

  void reference(const SpanInfo &detail) {
    const auto label = "[" + std::to_string(detail.noteId) + "]";

    if (!images.empty()) {
      text(label, true);

      return;
    }

    ensureParagraph();
    anchor(referenceTarget(detail.noteId, detail.referenceIndex), document.blocks.size());

    if (pendingSpace) {
      appendRun(" ");
      pendingSpace = false;
    }

    appendRun(label, noteTarget(detail.noteId));
  }

  void beginNote(const BlockInfo &detail) {
    noteId = detail.noteId;
    noteReferences = detail.referenceCount;
    notePrefixPending = true;
    anchor(noteTarget(noteId), document.blocks.size());
    text("[" + std::to_string(noteId) + "] ", true);
  }

  void finishNote() {
    ensureParagraph();

    for (unsigned index = 0; index < noteReferences; ++index) {
      const auto reference = index + 1;
      const auto target = referenceTarget(noteId, reference);

      // An image alternative has no interactive inline reference. Do not emit
      // a backlink to an anchor that was deliberately not created.
      if (document.anchors.contains(target)) {
        appendRun(" [back " + std::to_string(reference) + "]", target);
      }
    }

    flush();
    noteId = 0;
    noteReferences = 0;
    notePrefixPending = false;
  }
};

} // namespace

Document loadMarkdown(std::string_view validatedUtf8, const Limits &limits) {
  if (validatedUtf8.size() > limits.maxExpandedBytes || validatedUtf8.size() > MAX_MARKDOWN_SOURCE_BYTES) {
    limitExceeded("Markdown input exceeds the parser/content limit");
  }

  Markdown markdown(limits);

  markdown.document.format = BookFormat::MARKDOWN;
  markdown::parseBlocks(validatedUtf8, markdown, limits);

  if (markdown.document.blocks.empty()) {
    if (limits.maxBlocks == 0) {
      limitExceeded("Markdown blocks exceed the configured limit");
    }

    markdown.document.blocks.emplace_back(Paragraph{});
  }

  return std::move(markdown.document);
}
} // namespace reader::formats
