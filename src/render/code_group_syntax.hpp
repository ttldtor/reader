// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <reader/document.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <portals/code_syntax.hpp>
#include <span>
#include <stop_token>
#include <string_view>

namespace portals {
class BackgroundExecutor;
}

namespace reader::detail {
struct CodeGroupSyntaxState;
struct CodeGroupSyntaxTestAccess;
class CodeGroupDescriptor;

/** @brief Per-artifact limits and finite preview policy.
 * Ordinary groups have no syntax-specific size cap. Recognized transcript
 * compatibility retains the existing finite 128 KiB annotation-adapter limit.
 */
struct CodeGroupSyntaxOptions {
  std::size_t lexerBytes{4 * 1024 * 1024};               ///< Full-source vendor allocation capacity.
  std::uint64_t scratchBytes{4ULL * 1024 * 1024 * 1024}; ///< Full-source physical scratch quota.
  std::size_t previewBytes{64 * 1024};                   ///< Maximum finite input fragment, at most64KiB.
  std::size_t previewLexerBytes{1024 * 1024};            ///< Shared preview/vendor allocation capacity.
};

/** @brief Finite paragraph-relative projection, independent of the enclosing group's size. */
struct CodeGroupSyntaxProjection {
  portals::CodeSyntaxProjection projection; ///< Runs/cursor use canonical paragraph byte coordinates.
  portals::DocumentSyntaxAccuracy accuracy{portals::DocumentSyntaxAccuracy::NONE}; ///< Qualified precision.
};

/** @brief Optional syntax health; failures never reject the readable book. */
struct CodeGroupSyntaxStatus {
  std::optional<portals::CodeSyntaxFailure> failure; ///< Most recently observed finite failure, if available.
  bool refining{}; ///< A bounded entry is pending or running full-source qualification.
};

/** @brief Four-entry managed cache; heavy artifacts live only in executor worker storage.
 * One immutable book/group/profile key survives scrolling, presentation changes
 * and fragment requests. In-flight entries are not evicted to admit another
 * viewport: excess groups retain finite preview until a completed entry can be
 * reused. Completed entries use a bounded least-recently-used policy.
 * Recognized transcript groups use the existing complete finite annotation
 * adapter on workers, preserving prompt/output masking and original bytes.
 * Their sealed annotations live only in worker storage; oversized transcripts
 * retain readable content with a typed limit failure and never raw-code EXACT.
 *
 * Create/service/cancel belong to one UI owner. project belongs to a worker;
 * exact borrowing additionally requires the originating executor's job extent.
 * The caller keeps that executor alive through all jobs and cache retirement.
 * No scheduler, thread pool, UI callback or whole-book index is created here.
 */
class CodeGroupSyntaxCache {
public:
  /** @param budget Shared Reader root, charged before cache/provider/job/preview allocation.
   * @param options Positive configurable artifact and finite preview capacities.
   * @return Light cache or an exact metadata/options failure; no source is read.
   */
  static std::expected<std::shared_ptr<CodeGroupSyntaxCache>, portals::SourceError>
  create(std::shared_ptr<portals::SourceBudget> budget, CodeGroupSyntaxOptions options = {});

  ~CodeGroupSyntaxCache(); ///< Request cancellation/lease retirement; never join or destroy a heavy artifact on UI.
  CodeGroupSyntaxCache(const CodeGroupSyntaxCache &) = delete;
  CodeGroupSyntaxCache &operator=(const CodeGroupSyntaxCache &) = delete;

  /** @param book Admitted immutable book, pinned only for this worker invocation.
   * @param block Stable paragraph index within that book.
   * @param paragraphOffset First canonical paragraph byte represented by bytes.
   * @param bytes Finite unchanged UTF-8 fragment from that paragraph, at most previewBytes.
   * @param output Finite caller run storage, borrowed only during this call.
   * @param stop Independent viewport cancellation, never retained by a full-source job.
   * @param projectionBegin Optional paragraph-relative resume cursor within the SAME original bytes fragment.
   * @return Finite progress and accuracy, or typed optional failure. All returned
   * run offsets and nextSourceOffset are PARAGRAPH-relative. Preserve the entire
   * original bytes/paragraphOffset when resuming preview; dropping its prefix
   * starts a different local lexical context. On any failure discard all output.
   * Empty bytes return no roles and NONE without qualifying a new snapshot.
   * A busy/missing exact artifact falls back to local shared PREVIEW. The first
   * request records only a weak group descriptor; UI service creates its source.
   * Recognized transcripts instead preview the complete finite group with the
   * existing prompt/output adapter, preserving context between paragraphs.
   */
  std::expected<CodeGroupSyntaxProjection, portals::SourceError>
  project(std::shared_ptr<const Document> book, std::size_t block, std::uint64_t paragraphOffset,
          std::string_view bytes, std::span<portals::CodeSyntaxRun> output, std::stop_token stop = {},
          std::optional<std::uint64_t> projectionBegin = {});

  /** @param executor Borrowed live host; supportsWorkClass(LONG_RUNNING) and workerStorage are required for EXACT.
   * UI-only bounded admission/completion step. It creates cold sources and light
   * leases, never decodes/reads/joins. Unsupported hosts retain PREVIEW with a
   * typed optional status. Source-create WOULD_BLOCK without a precise demand is
   * not retried on its own credit releases; storage admission retries only after
   * external storage progress. Call once per existing application service cycle.
   */
  void service(portals::BackgroundExecutor &executor) noexcept;
  /** @return Allocation-free availability generation; UI may reflow while preserving its existing book anchor. */
  std::uint64_t epoch() const noexcept;
  /** @return Bounded thread-safe status snapshot; a concurrent mutation may temporarily omit a failure. */
  CodeGroupSyntaxStatus status() const noexcept;
  /** @brief UI-only stop and light retirement; no worker wait or heavy cache traversal occurs. */
  void cancel() noexcept;

private:
  friend struct CodeGroupSyntaxTestAccess;
  using SourceFactory = std::expected<std::shared_ptr<portals::ByteDocumentSource>, portals::DocumentError> (*)(
    const CodeGroupDescriptor &, std::shared_ptr<portals::SourceBudget>, void *);

  /** @param factory Private test cold-source factory; null restores the ordinary group source.
   * @param context Borrowed UI test context, kept alive through cache cancellation and joined worker teardown.
   * @return Success only on the creating UI thread before any entry/admission, otherwise a typed rejection.
   * The returned source must be immutable, seekable, independent-session capable,
   * created on this UI thread, and match the descriptor's fixed extent/revision.
   */
  std::expected<void, portals::SourceError> setSourceFactory(SourceFactory factory, void *context) noexcept;

  explicit CodeGroupSyntaxCache(std::shared_ptr<CodeGroupSyntaxState> state) noexcept;

  std::shared_ptr<CodeGroupSyntaxState> state_;
};
} // namespace reader::detail
