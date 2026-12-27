// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>

namespace reader::formats {
class MarkupNode;

enum class StyleWhiteSpace {
  NORMAL,
  PRE,
  PRE_WRAP
};

/** Specified values for one element; the markup traversal applies inheritance. */
struct CodeStyle {
  std::optional<StyleWhiteSpace> whiteSpace;
  std::optional<bool> monospace;
  std::optional<double> firstLineIndent; ///< Specified indent as a terminal viewport fraction; inherited by traversal.
  std::optional<double> spaceBefore;     ///< Nonnegative specified top margin in nominal rows; not inherited.
  std::optional<double> spaceAfter;      ///< Nonnegative specified bottom margin in nominal rows; not inherited.
  std::optional<double> leftInset;       ///< Specified left margin as a viewport fraction; not inherited.
  std::optional<double> rightInset;      ///< Specified right margin as a viewport fraction; not inherited.
};

/** Per-instance cumulative bounds, including repeated inline-style evaluation. */
struct CodeStyleLimits {
  std::size_t maxBytes{4 * 1024 * 1024};      ///< Stylesheet and inline CSS input bytes.
  std::size_t maxRules{4096};                 ///< Parsed blocks and top-level selector alternatives.
  std::size_t maxSelectorBytes{512};          ///< One raw selector/prelude and its compiled names.
  std::size_t maxMatchSteps{4 * 1024 * 1024}; ///< Token, traversal and comparison work units.
  std::size_t *sharedWorkRemaining{}; ///< Optional borrowed counter, exclusively accessed and outliving CodeStyles.
};

/** Bounded publisher CSS signals, independent of either supported DOM parser.
 * Owns compiled values/selectors only. No DOM or caller string is retained.
 * The instance is synchronous and requires exclusive access; counters are monotonic.
 * Unsupported selectors/properties/at-rules are ignored without broadening selectors.
 * A moved-from instance may be destroyed or assigned another instance.
 */
class CodeStyles {
public:
  /** @param limits Cumulative input/work bounds; zero permits no corresponding work. */
  explicit CodeStyles(CodeStyleLimits limits = {});
  ~CodeStyles();

  CodeStyles(CodeStyles &&) noexcept;
  CodeStyles &operator=(CodeStyles &&) noexcept;
  CodeStyles(const CodeStyles &) = delete;
  CodeStyles &operator=(const CodeStyles &) = delete;

  /** @param css Author stylesheet, borrowed only during this append call.
   * Appends supported rules in author cascade order.
   * Throws ReaderError(LIMIT_EXCEEDED) for work/input bounds, INVALID_DOCUMENT for
   * a parser failure, and std::bad_alloc for allocation failure. Counters are not
   * rolled back; an allocation failure can leave earlier compiled rules appended.
   */
  void append(std::string_view css);

  /** @param node Element view, borrowed together with its complete DOM for this call.
   * @return This element's cascaded specified values, including inline CSS.
   * Borrows the node and its complete DOM only for this call; never mutates them.
   * Importance precedes inline specificity. Monospace alone does not identify code.
   * Throws the same failures as append; no inherited values are synthesized.
   */
  CodeStyle evaluate(MarkupNode node);

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};
} // namespace reader::formats
