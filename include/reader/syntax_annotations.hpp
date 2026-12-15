// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "syntax.hpp"
#include <expected>
#include <memory>
#include <optional>
#include <portals/document_highlight_types.hpp>
#include <portals/model_position.hpp>
#include <stop_token>

namespace portals {
class TextAnnotations;
}

namespace reader {
/** @brief Semantic identity retained even when a consumer only supports its fallback. */
struct CodeAnnotationRole {
  std::string_view key;                          ///< Static namespaced identity; empty means no syntax override.
  std::optional<portals::SemanticRole> fallback; ///< Direct known fallback, never another extension key.
};

/** @brief Immutable logical code-region identity, separate from a view or presentation revision. */
struct CodeAnnotationContext {
  portals::ModelResource resource; ///< Logical book and compatible-history lineage.
  portals::SourceStamp session;    ///< Current source session; both fields must be nonzero.
  std::uint64_t revision{};        ///< Exact content revision, including identical bytes restored by Undo.
  std::uint64_t region{};          ///< Stable nonzero logical region within this book revision.
};

/** @brief Finite Reader-backend capacities, separate from authored-book span staging. */
struct CodeAnnotationOptions {
  std::size_t maxSourceBytes{128 * 1024};       ///< Input region cap for a nonpreemptible Lexilla invocation.
  std::size_t maxRuns{250000};                  ///< Maximum retained common semantic intervals.
  std::size_t maxResultBytes{32 * 1024 * 1024}; ///< Common role/run arena ceiling, including metadata.
  std::size_t maxBridgeBytes{12 * 1024 * 1024}; ///< Admission ceiling for known bridge buffers.
  std::size_t maxLexerBytes{4 * 1024 *
                            1024}; ///< Shared-engine requested heap capacity, separate from root/bridge bounds.
};

/** @param token Reader role, including authored and transcript roles.
 * @return Stable semantic key and direct fallback; NONE and invalid values mean no override.
 */
CodeAnnotationRole codeAnnotationRole(CodeToken token) noexcept;

/** @param key Namespaced role retained by the shared annotation result.
 * @return Exact Reader role for recognized keys, or NONE for an unknown extension.
 * Unknown keys remain intact in the shared result; this projection does not rewrite it.
 */
CodeToken codeAnnotationToken(std::string_view key) noexcept;

/** @param text Logical UTF-8 code bytes after format extraction, with synthetic region separators.
 * @param language Explicit supported name or alias; this entry point does not autodetect.
 * @param context Book/session/content revision and region identity, never a presentation revision.
 * @param budget Shared admission root retained by the immutable snapshot and result.
 * @param options Positive source, interval, result and known bridge-storage bounds.
 * @param stop Cancellation checked before and after the bounded nonpreemptible Lexilla call.
 * @return Validated owning source-byte annotations or a typed failure; source bytes are never edited.
 * An unavailable optional lexer returns UNSUPPORTED rather than exact plain classification.
 * The shared Portals engine classifies the complete finite region. This synchronous adapter does not provide
 * incremental checkpoints or preempt a lexer already executing. The caller serializes access to
 * borrowed inputs during this call; a returned result owns everything it needs thereafter.
 */
std::expected<std::shared_ptr<const portals::TextAnnotations>, portals::SourceError>
annotateCodeRegion(std::string_view text, std::string_view language, const CodeAnnotationContext &context,
                   std::shared_ptr<portals::SourceBudget> budget, const CodeAnnotationOptions &options = {},
                   std::stop_token stop = {});
} // namespace reader
