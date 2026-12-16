// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <reader/document.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <portals/document_source.hpp>
#include <stop_token>

namespace reader::detail {
class CodeGroupDescriptor;

/** @brief Describe one immutable contiguous code region without copying its text.
 * @param document Existing admitted immutable book, borrowed strongly only during this worker call.
 * @param seedBlock A paragraph within the requested nonzero group, or a standalone preformatted paragraph.
 * @param stop Cancellation checked between metadata records.
 * @return Validated weak descriptor, or INVALID_ARGUMENT/CANCELLED/POSITION_EXHAUSTED.
 * A nonzero group includes adjacent paragraphs with the same codeGroup. A zero
 * group includes only seedBlock. One synthetic LF joins each pair of existing
 * paragraphs, matching the finite annotation adapter; no terminal LF is added.
 * Call on a worker. No scalar decoding, language detection or source-sized allocation occurs.
 */
std::expected<CodeGroupDescriptor, portals::SourceError>
describeCodeGroup(std::shared_ptr<const Document> document, std::size_t seedBlock, std::stop_token stop = {});

/** @brief Immutable validated coordinates bound to one weak book owner.
 * Copies retain only a weak reference and fixed metadata. An expired book never
 * becomes a replacement book, even if another allocation reuses its address.
 */
class CodeGroupDescriptor {
public:
  /** @return Inclusive immutable source block index. */
  std::size_t firstBlock() const noexcept;
  /** @return Exclusive immutable source block index. */
  std::size_t endBlock() const noexcept;
  /** @return Exact virtual UTF-8 byte extent, including interparagraph LF bytes. */
  std::uint64_t extent() const noexcept;
  /** @return Authored contiguous group identity; zero denotes a single paragraph. */
  std::size_t group() const noexcept;
  /** @return Static selected profile, or null when no lexical policy was selected. */
  const portals::CodeLanguageProfile *profile() const noexcept;

  /** @param document Caller-owned immutable book, borrowed only during this worker call.
   * @param block Paragraph within this descriptor's block interval.
   * @param paragraphByte Original canonical byte boundary within that paragraph; EOF is accepted.
   * @param stop Cancellation checked between metadata records.
   * @return Virtual group byte position, or CLOSED/STALE_SOURCE/INVALID_ARGUMENT/CANCELLED.
   * Performs a metadata-only prefix walk; it does not prove a scalar/grapheme
   * boundary. The caller retains the book and its own projection proof.
   */
  std::expected<std::uint64_t, portals::SourceError>
  offset(const Document &document, std::size_t block, std::uint64_t paragraphByte, std::stop_token stop = {}) const;

private:
  friend std::expected<CodeGroupDescriptor, portals::SourceError> describeCodeGroup(std::shared_ptr<const Document>,
                                                                                    std::size_t, std::stop_token);
  friend class CodeGroupSource;
  friend class CodeGroupProvider;

  CodeGroupDescriptor(std::weak_ptr<const Document> document, const Document *identity, std::size_t first,
                      std::size_t end, std::uint64_t bytes, std::size_t group,
                      const portals::CodeLanguageProfile *profile) noexcept;

  std::weak_ptr<const Document> document_;
  const Document *identity_{};
  std::size_t first_{};
  std::size_t end_{};
  std::uint64_t bytes_{};
  std::size_t group_{};
  const portals::CodeLanguageProfile *profile_{};
};

/** @brief Cold original-byte source for an already admitted immutable code group.
 * Creation belongs on the eventual source/UI owner thread. The provider keeps
 * only the descriptor's weak book reference. A worker read session pins the
 * immutable book until successful seal or worker destruction. Reads copy only
 * the requested finite bytes; there is no concatenated group/string/index.
 * Sequential reads retain one fixed cursor. Backward/random reads may walk
 * preceding span metadata, with cancellation between records.
 */
class CodeGroupSource {
public:
  /** @param descriptor Worker-validated coordinates and their original weak book owner.
   * @param budget Shared root charging provider/session metadata and ordinary SDK source pages.
   * @param options SDK page/envelope bounds; no logical group-size cap is introduced.
   * @return Cold owner or an exact admission/option failure; no book lock, scan or read occurs.
   * An already expired descriptor can be created cold and later fails CLOSED on
   * the worker. The data revision is always one; source stamps distinguish groups.
   * Canonical code consumers select explicit UTF-8 with BOM recognition disabled
   * so an authored leading U+FEFF remains content. This source preserves all bytes.
   */
  static std::expected<CodeGroupSource, portals::DocumentError> create(CodeGroupDescriptor descriptor,
                                                                       std::shared_ptr<portals::SourceBudget> budget,
                                                                       portals::DocumentSourceOptions options = {});

  /** @return Shared cold byte source; inspect/read/session operations remain worker-only. */
  std::shared_ptr<portals::ByteDocumentSource> source() const noexcept;

private:
  explicit CodeGroupSource(std::shared_ptr<portals::ByteDocumentSource> source) noexcept;

  std::shared_ptr<portals::ByteDocumentSource> source_;
};
} // namespace reader::detail
