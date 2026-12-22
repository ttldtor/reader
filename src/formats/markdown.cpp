// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "markdown.hpp"
#include "internal.hpp"
#include "xhtml_entities.h"

#include <algorithm>
#include <exception>
#include <limits>
#include <md4c.h>
#include <new>
#include <unordered_map>
#include <utility>

namespace reader::formats {
namespace {
constexpr unsigned MAX_MARKDOWN_NESTING = 256;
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

// MD4C deliberately reports references verbatim. Decode only these original
// callbacks/slices; never rescan decoded text (including text inside code).
template <class Sink> void decodePiece(MD_TEXTTYPE type, std::string_view text, Sink &&sink) {
  if (type == MD_TEXT_NULLCHAR) {
    sink("\xef\xbf\xbd");

    return;
  }

  if (type != MD_TEXT_ENTITY || text.size() < 3) {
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

class Markdown {
public:
  explicit Markdown(const Limits &limits, std::string_view input)
      : input(input), limits(limits), budget{0, limits.maxExpandedBytes} {
  }

  std::exception_ptr failure;
  bool nativeAllocationFailure{};
  bool nativeLimitFailure{};
  Document document;

  void enterBlock(MD_BLOCKTYPE type, void *detail) {
    enterNesting();
    hardBreakContinuation = false;

    switch (type) {
    case MD_BLOCK_QUOTE:
      flush();
      budget.charge(sizeof(unsigned));
      quoteIndents.push_back(items.empty() ? 0 : items.back().indent);
      ++quotes;
      containerGapPending = containerGapPending || items.empty();

      break;
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
      finishPendingItem();
      flush();
      containerGapPending = containerGapPending || items.empty();
      lists.push_back({type == MD_BLOCK_OL, type == MD_BLOCK_OL ? static_cast<MD_BLOCK_OL_DETAIL *>(detail)->start : 1,
                       type == MD_BLOCK_OL ? static_cast<MD_BLOCK_OL_DETAIL *>(detail)->is_tight != 0
                                           : static_cast<MD_BLOCK_UL_DETAIL *>(detail)->is_tight != 0});

      break;
    case MD_BLOCK_LI:
      flush();
      beginItem(*static_cast<MD_BLOCK_LI_DETAIL *>(detail));

      break;
    case MD_BLOCK_H:
      flush();
      heading = static_cast<MD_BLOCK_H_DETAIL *>(detail)->level;
      headingStart = document.blocks.size();
      headingTitle.clear();

      break;
    case MD_BLOCK_CODE:
      flush();
      beginCode(*static_cast<MD_BLOCK_CODE_DETAIL *>(detail));

      break;
    case MD_BLOCK_HR:
      flush();
      text("---", false);
      flush();

      break;
    case MD_BLOCK_TABLE:
      flush();
      tableGroup = ++tableGroups;
      tableStart = document.blocks.size();

      break;
    case MD_BLOCK_P:
    case MD_BLOCK_TR:
      flush();

      break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
      beginCell(type == MD_BLOCK_TH, *static_cast<MD_BLOCK_TD_DETAIL *>(detail));

      break;
    case MD_BLOCK_FOOTNOTE_DEF:
      flush();
      beginNote(*static_cast<MD_BLOCK_FOOTNOTE_DEF_DETAIL *>(detail));

      break;
    default:
      break;
    }
  }

  void leaveBlock(MD_BLOCKTYPE type, void *) {
    switch (type) {
    case MD_BLOCK_H:
      finishHeading();
      heading = 0;

      break;
    case MD_BLOCK_CODE:
      flush(true);
      blockCode = false;
      language.clear();
      group = 0;

      break;
    case MD_BLOCK_LI:
      finishPendingItem();
      flush();
      items.pop_back();

      break;
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
      flush();
      containerGapPending = containerGapPending || lists.size() == 1;
      lists.pop_back();

      break;
    case MD_BLOCK_QUOTE:
      flush();
      --quotes;
      quoteIndents.pop_back();
      containerGapPending = containerGapPending || items.empty();

      break;
    case MD_BLOCK_P:
    case MD_BLOCK_TR:
    case MD_BLOCK_DOC:
      flush();

      break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
      current.tableCells.back().end = tableBytes;
      pendingSpace = false;
      tableHeader = false;

      break;
    case MD_BLOCK_TABLE:
      flush();
      finishTable();
      tableGroup = 0;

      break;
    case MD_BLOCK_FOOTNOTE_DEF:
      finishNote();

      break;
    default:
      break;
    }

    --nesting;
  }

  void enterSpan(MD_SPANTYPE type, void *detail) {
    enterNesting();

    switch (type) {
    case MD_SPAN_EM:
      ++italic;

      break;
    case MD_SPAN_STRONG:
      ++bold;

      break;
    case MD_SPAN_CODE:
      ++inlineCode;

      break;
    case MD_SPAN_A: {
      auto href = attribute(static_cast<MD_SPAN_A_DETAIL *>(detail)->href);

      if (!href.starts_with('#')) {
        href.clear();
      } else {
        href = internalTarget({}, href);
      }

      links.push_back(std::move(href));

      break;
    }
    case MD_SPAN_IMG: {
      if (images.empty() && tableGroup == 0) {
        finishPendingItem();
        flush();
      }

      auto uri = attribute(static_cast<MD_SPAN_IMG_DETAIL *>(detail)->src);

      images.push_back({std::move(uri), {}});

      break;
    }
    case MD_SPAN_FOOTNOTE_REF:
      reference(*static_cast<MD_SPAN_FOOTNOTE_REF_DETAIL *>(detail));

      break;
    default:
      break;
    }
  }

  void leaveSpan(MD_SPANTYPE type, void *) {
    switch (type) {
    case MD_SPAN_EM:
      --italic;

      break;
    case MD_SPAN_STRONG:
      --bold;

      break;
    case MD_SPAN_CODE:
      --inlineCode;

      break;
    case MD_SPAN_A:
      links.pop_back();

      break;
    case MD_SPAN_IMG:
      finishImage();

      break;
    default:
      break;
    }

    --nesting;
  }

  void textCallback(MD_TEXTTYPE type, std::string_view value) {
    // MD4C may also supply synthetic newlines; only retain offsets into its input.
    const auto address = reinterpret_cast<std::uintptr_t>(value.data());
    const auto base = reinterpret_cast<std::uintptr_t>(input.data());

    if (!value.empty() && address >= base && address - base < input.size()) {
      ensureParagraph();
      if (!current.sourceByteOffset)
        current.sourceByteOffset = address - base;
    }

    if (type == MD_TEXT_SOFTBR) {
      text(" ", false);
    } else if (type == MD_TEXT_BR) {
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
        text(decoded, type == MD_TEXT_CODE || blockCode || inlineCode != 0);
      });
    }
  }

private:
  std::string_view input;
  const Limits &limits;
  Budget budget;
  Paragraph current;
  std::size_t paragraphBytes{};
  std::size_t tableBytes{};
  bool active{};
  bool pendingSpace{};
  bool hardBreakContinuation{};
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

  void enterNesting() {
    if (nesting >= MAX_MARKDOWN_NESTING) {
      limitExceeded("Markdown nesting exceeds the supported limit");
    }

    ++nesting;
  }

  std::string attribute(const MD_ATTRIBUTE &value, std::size_t maximum = std::numeric_limits<std::size_t>::max()) {
    std::string result;
    std::size_t index{};

    while (value.substr_offsets && value.substr_offsets[index] < value.size) {
      const auto start = value.substr_offsets[index];
      const auto end = value.substr_offsets[index + 1];

      decodePiece(value.substr_types[index], std::string_view(value.text + start, end - start),
                  [&](std::string_view text) {
                    if (text.size() > maximum - result.size()) {
                      limitExceeded("Markdown attribute exceeds the supported limit");
                    }

                    budget.append(result, text);
                  });
      ++index;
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
      const bool followsImage = !document.blocks.empty() && std::holds_alternative<ImageBlock>(document.blocks.back());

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

      while (offset < value.size() && !asciiSpace(static_cast<unsigned char>(value[offset]))) {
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
    active = false;
  }

  void beginCode(const MD_BLOCK_CODE_DETAIL &detail) {
    blockCode = true;

    if (codeGroups >= limits.maxBlocks) {
      limitExceeded("Markdown code regions exceed the configured limit");
    }

    group = ++codeGroups;
    language = attribute(detail.lang, MAX_CODE_LANGUAGE_BYTES);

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

  void beginCell(bool header, const MD_BLOCK_TD_DETAIL &detail) {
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

    const auto alignment = detail.align == MD_ALIGN_RIGHT    ? Alignment::RIGHT
                           : detail.align == MD_ALIGN_CENTER ? Alignment::CENTER
                                                             : Alignment::LEFT;

    current.tableCells.push_back({tableBytes, tableBytes, alignment});
  }

  void beginItem(const MD_BLOCK_LI_DETAIL &detail) {
    std::string marker;

    if (!lists.empty() && lists.back().ordered) {
      marker = std::to_string(lists.back().next++) + ". ";
    } else {
      marker = "- ";
    }

    if (detail.is_task) {
      marker += detail.task_mark == ' ' ? "[ ] " : "[x] ";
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

  void reference(const MD_SPAN_FOOTNOTE_REF_DETAIL &detail) {
    const auto label = "[" + std::to_string(detail.id) + "]";

    if (!images.empty()) {
      text(label, true);

      return;
    }

    ensureParagraph();
    anchor(referenceTarget(detail.id, detail.ref_id), document.blocks.size());

    if (pendingSpace) {
      appendRun(" ");
      pendingSpace = false;
    }

    appendRun(label, noteTarget(detail.id));
  }

  void beginNote(const MD_BLOCK_FOOTNOTE_DEF_DETAIL &detail) {
    noteId = detail.id;
    noteReferences = detail.ref_count;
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
  }
};

// Every C entry point has one exception barrier. The parser owns no C++ state;
// its abort path frees native allocations before the original error is rethrown.
template <class Action> int callback(void *userdata, Action &&action) noexcept {
  auto &markdown = *static_cast<Markdown *>(userdata);

  try {
    action(markdown);

    return 0;
  } catch (...) {
    markdown.failure = std::current_exception();

    return 1;
  }
}
} // namespace

Document loadMarkdown(std::string_view validatedUtf8, const Limits &limits) {
  if (validatedUtf8.size() > limits.maxExpandedBytes || validatedUtf8.size() > std::numeric_limits<MD_SIZE>::max()) {
    limitExceeded("Markdown input exceeds the parser/content limit");
  }

  Markdown markdown(limits, validatedUtf8);
  MD_PARSER parser{};

  markdown.document.format = BookFormat::MARKDOWN;

  parser.flags = MD_FLAG_NOHTML | MD_FLAG_TABLES | MD_FLAG_TASKLISTS | MD_FLAG_FOOTNOTES;
  parser.enter_block = [](MD_BLOCKTYPE type, void *detail, void *userdata) {
    return callback(userdata, [&](Markdown &state) {
      state.enterBlock(type, detail);
    });
  };
  parser.leave_block = [](MD_BLOCKTYPE type, void *detail, void *userdata) {
    return callback(userdata, [&](Markdown &state) {
      state.leaveBlock(type, detail);
    });
  };
  parser.enter_span = [](MD_SPANTYPE type, void *detail, void *userdata) {
    return callback(userdata, [&](Markdown &state) {
      state.enterSpan(type, detail);
    });
  };
  parser.leave_span = [](MD_SPANTYPE type, void *detail, void *userdata) {
    return callback(userdata, [&](Markdown &state) {
      state.leaveSpan(type, detail);
    });
  };
  parser.text = [](MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *userdata) {
    return callback(userdata, [&](Markdown &state) {
      state.textCallback(type, std::string_view(text, size));
    });
  };

  parser.debug_log = [](const char *message, void *userdata) noexcept {
    auto &state = *static_cast<Markdown *>(userdata);
    const std::string_view diagnostic(message);

    if (diagnostic == "malloc() failed." || diagnostic == "realloc() failed.") {
      state.nativeAllocationFailure = true;
    } else if (diagnostic == "Too many link reference definition instantiations.") {
      state.nativeLimitFailure = true;
    }
  };

  const auto result = md_parse(validatedUtf8.empty() ? "" : validatedUtf8.data(),
                               static_cast<MD_SIZE>(validatedUtf8.size()), &parser, &markdown);

  if (markdown.failure) {
    std::rethrow_exception(markdown.failure);
  }

  if (markdown.nativeAllocationFailure) {
    throw std::bad_alloc();
  }

  if (markdown.nativeLimitFailure) {
    limitExceeded("Markdown reference expansion exceeds the parser limit");
  }

  if (result != 0) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Markdown parser runtime failure");
  }

  if (markdown.document.blocks.empty()) {
    if (limits.maxBlocks == 0) {
      limitExceeded("Markdown blocks exceed the configured limit");
    }

    markdown.document.blocks.emplace_back(Paragraph{});
  }

  return std::move(markdown.document);
}
} // namespace reader::formats
