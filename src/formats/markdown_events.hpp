// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "reader/document.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace reader::formats {
class ParseBudget;

namespace markdown {
/** Internal events borrow their string slices only for the synchronous sink call. */
enum class BlockKind {
  DOCUMENT,
  QUOTE,
  UNORDERED_LIST,
  ORDERED_LIST,
  ITEM,
  HEADING,
  CODE,
  THEMATIC_BREAK,
  TABLE,
  PARAGRAPH,
  ROW,
  HEADER_CELL,
  CELL,
  FOOTNOTE
};
enum class SpanKind {
  EMPHASIS,
  STRONG,
  CODE,
  LINK,
  IMAGE,
  FOOTNOTE_REFERENCE
};
enum class TextKind {
  NORMAL,
  ENTITY,
  CODE,
  NULL_CHARACTER,
  SOFT_BREAK,
  HARD_BREAK
};

struct BlockInfo {
  std::uint64_t start{1};
  unsigned level{};
  bool tight{};
  bool task{};
  char taskMark{' '};
  Alignment alignment{Alignment::LEFT};
  std::string_view language;
  unsigned noteId{};
  unsigned referenceCount{};
};

struct SpanInfo {
  std::string_view destination;
  unsigned noteId{};
  unsigned referenceIndex{};
  bool literalDestination{};
};

/** Internal owning model adapter. Exceptions propagate and abort the entire parse. */
class Sink {
public:
  virtual ~Sink() = default;
  virtual void enterBlock(BlockKind kind, const BlockInfo &info = {}) = 0;
  virtual void leaveBlock(BlockKind kind) = 0;
  virtual void enterSpan(SpanKind kind, const SpanInfo &info = {}) = 0;
  virtual void leaveSpan(SpanKind kind) = 0;
  virtual void textPart(TextKind kind, std::string_view text) = 0;
  virtual void sourceOffset(std::size_t offset) = 0;
};

struct LinkReference {
  std::string destination;
};

using LinkReferences = std::unordered_map<std::string, LinkReference>;

struct FootnoteReference {
  unsigned id{};
  unsigned referenceIndex{};
};

/** All borrowed context and source data outlive parseInline, never its return. */
struct InlineContext {
  const LinkReferences &references;
  std::function<std::optional<FootnoteReference>(std::string_view)> footnote;
  ParseBudget &work;
  unsigned maxNesting{256};
  std::size_t maxScratchBytes{128 * 1024 * 1024};
  std::function<void(std::size_t)> sourceOffset{};
};

/** Return the first byte after a complete parenthesized link target, if present. */
std::optional<std::size_t> linkTargetEnd(std::string_view input, std::size_t start, ParseBudget &work);
/** Normalize reference labels for case-insensitive lookup and collapsed ASCII whitespace. */
std::string normalizeReferenceLabel(std::string_view label);
/** Emit inline structure synchronously. Delimiters in code are always literal. */
void parseInline(std::string_view input, Sink &sink, const InlineContext &context, unsigned nesting = 0);
/** Emit block structure synchronously; input must be strict UTF-8 with normalized LF. */
void parseBlocks(std::string_view input, Sink &sink, const Limits &limits);
} // namespace markdown
} // namespace reader::formats
