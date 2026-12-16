// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "document.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <portals/document_encoding.hpp>
#include <portals/document_source.hpp>

namespace reader {
/** @brief Bounded raw-file policy; limits apply to windows, never to the complete file. */
struct TextFileOptions {
  std::size_t pageBytes{64 * 1024};  ///< Positive original-byte window, at most 64 KiB.
  std::size_t workBytes{256 * 1024}; ///< Positive decoder input work per advance.
};

/** @brief Recognize only large standalone TXT paths without loading their contents.
 * @param path Existing source candidate; only .txt/.text extensions are eligible.
 * @param eagerBytes Largest input kept on the existing eager text path.
 * @return True when size exceeds the threshold and bounded signature classification is inconclusive text.
 * @throws ReaderError On genuine filesystem/probe errors. Known container signatures are never admitted as text.
 */
bool isLargeTextFile(const std::filesystem::path &path, std::uint64_t eagerBytes = Limits{}.maxFileBytes);

/** @brief Classify large standalone plain text or recognized source without eager loading.
 * Filename/source mappings match the eager source loader. Strong signatures veto this
 * route even for generic or malformed ZIP packages; probes are bounded to 4 KiB.
 * @param path Existing candidate; TXT/text or a sourceLanguageForPath-recognized name.
 * @param eagerBytes Largest input kept on the existing eager loader.
 * @return TEXT or SOURCE above the threshold, otherwise nullopt. No content is retained.
 * @throws ReaderError On genuine filesystem/probe errors; resource-limited containers
 * remain excluded instead of bypassing their original limits.
 */
std::optional<BookFormat> largeTextFileFormat(const std::filesystem::path &path,
                                              std::uint64_t eagerBytes = Limits{}.maxFileBytes);

/** @brief Select cold bounded presentation for every source file and large plain text.
 * Uses the same 4 KiB signature probe and strong container/ZIP veto as
 * largeTextFileFormat. Existing size-only dispatch helpers retain their behavior.
 * @param path Existing TXT/text or recognized standalone source candidate.
 * @param eagerBytes Largest plain TEXT input retained on the eager path.
 * @return SOURCE at any size, including empty; TEXT only above eagerBytes; otherwise nullopt.
 * @throws ReaderError On genuine filesystem/probe errors. Container limits are never bypassed.
 */
std::optional<BookFormat> boundedTextFileFormat(const std::filesystem::path &path,
                                                std::uint64_t eagerBytes = Limits{}.maxFileBytes);

/** @brief SDK admission failure retaining the exact native/budget cause. */
class TextFileSourceError final : public ReaderError {
public:
  /** @brief Retain the original SDK failure independently of its human-readable description.
   * @param category Reader error category.
   * @param message Owning diagnostic.
   * @param cause Exact source/native/admission failure.
   */
  TextFileSourceError(ErrorCode category, std::string message, portals::DocumentError cause);

  portals::DocumentError cause; ///< Original source code, native error and reservation demand/peak.
};

/** @brief Cold owning raw-text backend, sharing one source and budget with views and search.
 * Factories never inspect or read provider bytes. Every source operation belongs on a worker;
 * creating the descriptor and its ByteDocumentSource belongs on the eventual UI thread.
 * AUTO uses BOM/UTF-8 projection policy and remains provisional. Reaching EOF after
 * a byte seek does not establish full-prefix validation; this owner never claims it.
 * No whole-file validity, exact line count, normalized copy or syntax cache is implied.
 */
class TextFileSource {
public:
  /** @brief Retain an unopened native file provider on the supplied aggregate root.
   * @param path Owned native path; source I/O is deferred to managed workers.
   * @param budget Existing Reader aggregate root, shared with every viewport/search owner.
   * @param load Explicit codec and AUTO/literal layout; REFLOW is unsupported by this backend.
   * @param options Positive bounded page/work limits.
   * @return Cold owner; missing/unreadable files fail later through source operations.
   * @throws ReaderError On unsupported codec/layout, invalid configuration or SDK admission failure.
   */
  static TextFileSource file(std::filesystem::path path, std::shared_ptr<portals::SourceBudget> budget,
                             LoadOptions load = {}, TextFileOptions options = {});

  /** @brief Retain a caller-owned bounded provider without copying its input.
   * @param provider Existing worker-safe provider; no metadata/read callback is invoked here.
   * @param budget Existing aggregate root used by source pages, decoding and search.
   * @param load Explicit codec and AUTO/literal layout.
   * @param options Positive bounded page/work limits.
   * @return Cold source owner with original-byte coordinates, including offsets above 4 GiB.
   * @throws ReaderError On unsupported codec/layout, invalid configuration or SDK admission failure.
   */
  static TextFileSource create(std::shared_ptr<portals::ByteDocumentProvider> provider,
                               std::shared_ptr<portals::SourceBudget> budget, LoadOptions load = {},
                               TextFileOptions options = {});

  /** @brief Observe the shared original-byte source without reading it.
   * @return Owning source pin suitable for ui::document and DocumentSearchSession.
   */
  std::shared_ptr<portals::ByteDocumentSource> source() const noexcept;

  /** @brief Observe strict decoding and decoded-NUL rejection for this backend.
   * @return Copyable decoder policy; constructing a decoder does not establish full-file validity.
   */
  portals::DocumentDecoderOptions decoderOptions() const noexcept;

  /** @brief Observe the requested codec independently of validation progress.
   * @return Caller policy, including AUTO/STRICT_AUTO when no explicit codec was requested.
   */
  TextEncoding requestedEncoding() const noexcept;

private:
  TextFileSource(std::shared_ptr<portals::ByteDocumentSource> source, portals::DocumentDecoderOptions decoder,
                 TextEncoding requested);

  std::shared_ptr<portals::ByteDocumentSource> source_;
  portals::DocumentDecoderOptions decoder_;
  TextEncoding requested_;
};
} // namespace reader
