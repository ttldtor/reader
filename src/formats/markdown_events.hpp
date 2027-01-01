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
  std::uint64_t start{1};               ///< First ordinal of an ordered list.
  unsigned level{};                     ///< Heading level, from one through six.
  bool tight{};                         ///< List items omit paragraph gaps when true.
  bool task{};                          ///< The item starts with a task checkbox.
  char taskMark{' '};                   ///< Original task state, space or x/X.
  Alignment alignment{Alignment::LEFT}; ///< Authored table-cell alignment.
  std::string_view language{};          ///< Borrowed raw first code-info token.
  unsigned noteId{};                    ///< One-based footnote identity assigned on first use.
  unsigned referenceCount{};            ///< References known when a note is emitted.
};

struct SpanInfo {
  std::string_view destination; ///< Borrowed raw link/image attribute.
  unsigned noteId{};            ///< One-based footnote identity assigned on first use.
  unsigned referenceIndex{};    ///< One-based occurrence of this footnote.
  bool literalDestination{};    ///< Autolinks bypass Markdown attribute decoding.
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
  unsigned referenceIndex{}; ///< One-based occurrence of this footnote.
};

/** All borrowed context and source data outlive parseInline, never its return. */
struct InlineContext {
  const LinkReferences &references; ///< Borrowed global definitions.
  std::function<std::optional<FootnoteReference>(std::string_view)> footnote;
  ParseBudget &work;                               ///< Shared monotonically consumed work units.
  unsigned maxNesting{256};                        ///< Maximum active block/inline event nesting.
  std::size_t maxScratchBytes{128 * 1024 * 1024};  ///< Temporary allocation budget in bytes.
  std::function<void(std::size_t)> sourceOffset{}; ///< Synchronous relative-byte observer.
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
