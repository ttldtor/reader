// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "document.hpp"
#include <portals/code_language.hpp>
#include <span>
#include <string>
#include <string_view>

namespace reader {
/** @brief Source-token-only, heuristic-enabled, or disabled code presentation. */
enum class SyntaxMode {
  AUTO,
  AUTHOR,
  OFF
};

/** @brief Bounded code-highlighting controls, independent of whitespace/layout policy.
 * AUTO uses strong block evidence and a weak unambiguous book-title context for
 * code-shaped regions. Transcript overlays never alter published source bytes.
 */
struct SyntaxOptions {
  SyntaxMode mode{SyntaxMode::AUTO};     ///< Author metadata first; infer missing languages by default.
  std::string language;                  ///< Optional language override for regions without an author language hint.
  std::size_t maxBlockBytes{128 * 1024}; ///< Larger regions retain author presentation without lexical inference.
  std::size_t maxProbeBytes{16 * 1024};  ///< Prefix bound for heuristic language evidence.
  std::size_t maxTokenRuns{250000};      ///< Aggregate output-run cap; later regions retain author presentation.
  std::size_t maxAnnotationBytes{32 * 1024 * 1024}; ///< Aggregate staged run/text/link bytes; not total RSS.
  std::size_t maxSharedBytes{64 * 1024 * 1024}; ///< Shared snapshot/result/bridge admission for highlightCode; not RSS.
  std::size_t maxLexerBytes{4 * 1024 *
                            1024}; ///< Per-region shared lexer heap capacity; root admission remains separate.
};

/** @brief Shared immutable metadata; runtime coverage is qualified separately. */
using CodeLanguage = portals::CodeLanguageProfile;

/** @param document Owning book, exclusively borrowed for this synchronous call.
 * @param options Syntax mode, optional fallback language and positive work bounds.
 * @return Nothing. Preserves text, authored styles, block/anchor indices and resources.
 * Replaces effective token/language annotations; repeated calls are deterministic.
 * Rebuilds span storage and annotation strings, invalidating references/views/iterators
 * into those values. Block indices, source characters, anchors and resources remain stable.
 * A failure can leave annotations on earlier regions updated; no whole-document rollback.
 * Throws ReaderError for invalid options or a lexer bridge contract failure;
 * allocation failure remains std::bad_alloc.
 */
void highlightCode(Document &document, const SyntaxOptions &options = {});
/** @param document Exclusively borrowed book; retained text and authored spans stay intact.
 * @param options Author/override/inference policy and finite language-probe bounds.
 * @return Nothing. Clears computed tokens and records static codeProfile selection
 * for deferred shared-engine work. Does not run a lexer, read a source or create
 * scratch files; suitable for preparing UI-owned immutable book state.
 * Throws ReaderError for invalid options; allocation failure remains std::bad_alloc.
 */
void prepareCodeHighlighting(Document &document, const SyntaxOptions &options = {});

/** @return Static, immutable supported language/family catalogue; no detector accuracy guarantee. */
std::span<const CodeLanguage> codeLanguages() noexcept;
/** @param name Case-insensitive language name or alias.
 * @return Canonical registry identifier or empty when no language/family is recognized.
 */
std::string_view canonicalCodeLanguage(std::string_view name) noexcept;
/** @param classes Space-separated author classes such as Pygments or highlight.js token classes.
 * @return Recognized role, or NONE for classes without a supported semantic mapping.
 */
CodeToken authoredCodeToken(std::string_view classes) noexcept;
} // namespace reader
