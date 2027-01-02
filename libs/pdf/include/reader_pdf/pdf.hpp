// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

/** @file
 * @brief Bounded, independent PDF content parsing and RGB24 page rendering.
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <vector>

namespace reader_pdf {
/** @brief Failure category. Unsupported inputs may use a compatible PDF engine. */
enum class ErrorCode {
  INVALID,
  UNSUPPORTED,
  LIMIT,
  CANCELLED
};

/** @brief Owning diagnostic with a stable failure category. */
class Error : public std::runtime_error {
public:
  /** @param code Failure category. @param message Owning diagnostic text. */
  Error(ErrorCode code, std::string message);
  /** @return The original failure category. */
  ErrorCode code() const noexcept;

private:
  ErrorCode code_;
};

/** @brief Independent parser, syntax, source and decoded-pixel limits. */
struct Limits {
  std::size_t maxFileBytes{32 * 1024 * 1024};    ///< Owning source bytes.
  std::size_t maxObjects{100000};                ///< Xref entries and syntax values.
  std::size_t maxPages{10000};                   ///< Accepted pages.
  std::size_t maxDepth{64};                      ///< Object syntax and page-tree depth, 1..256.
  std::size_t maxSyntaxBytes{16 * 1024 * 1024};  ///< Conservative cumulative syntax charges.
  std::size_t maxWorkUnits{64 * 1024 * 1024};    ///< Lexer or raster loop work.
  std::size_t maxDecodedBytes{64 * 1024 * 1024}; ///< Decoded samples per render or RGB raster.
  std::size_t maxOutlineEntries{100000}; ///< All visited outline nodes, including entries without a destination.
  bool basicStructureOnly{}; ///< Decline revisions, page labels and annotations for eager compatibility selection.
};

/** @brief Local outline destination in document order. */
struct Bookmark {
  std::string title;  ///< Owning UTF-8 title.
  std::size_t page{}; ///< Zero-based page index.
  unsigned depth{};   ///< Zero for top-level items.
};

/** @brief Optional synchronous zlib stream expansion for PDF content, fonts and object data.
 * Input and stop token are borrowed for this call. The byte limit must be
 * enforced during expansion. Return the complete owned data or throw.
 */
using Inflate = std::function<std::vector<std::uint8_t>(std::span<const std::uint8_t>, std::size_t, std::stop_token)>;

/** @brief Immutable page geometry in PDF points before clockwise rotation. */
struct PageInfo {
  double widthPoints{};  ///< Positive visible width, 72 points per inch.
  double heightPoints{}; ///< Positive visible height.
  unsigned rotation{};   ///< Clockwise quarter-turn rotation, 0, 90, 180 or 270.
};

/** @brief Complete owning, tightly packed top-down RGB24 raster. */
struct Image {
  std::size_t width{};              ///< Width in pixels.
  std::size_t height{};             ///< Height in pixels.
  std::vector<std::uint8_t> pixels; ///< Exactly width * height * 3 bytes.
};

/** @brief Accepted optional image stream encoding. */
enum class ImageEncoding {
  JPEG,
  FLATE,
  JPX ///< JPEG 2000 codestream or container with a declared PDF color space.
};

/** @brief Synchronous optional stream decoder.
 * Arguments are encoded bytes, encoding, authored image width, height, components
 * (one for gray or a sample index, three for RGB, four for CMYK) and cooperative cancellation.
 * For a packed one-bit Flate image, width is ceil(authored width / 8), height
 * is the authored row count and components is one. Return the packed row bytes.
 * The core expands those rows after output admission with a separate sample charge.
 * Return exactly width * height * components top-down samples. The callable and
 * byte view are borrowed only during renderPage. Exceptions propagate unchanged.
 * The callback must enforce the supplied dimensions before allocating its output.
 */
using DecodeImage = std::function<std::vector<std::uint8_t>(std::span<const std::uint8_t>, ImageEncoding, std::size_t,
                                                            std::size_t, unsigned, std::stop_token)>;

/** @brief Synchronous admission of width * height * 3 output bytes, before allocation.
 * The callback may throw or reenter the library. It is not retained. The renderer
 * keeps neither an output alias nor the callback after returning.
 */
using AdmitPixels = std::function<void(std::size_t)>;

/** @brief Immutable accepted PDF document with owning source bytes.
 * Concurrent const calls use independent decoder and raster state. The callback
 * supplied to each render must itself be safe for that calling context.
 */
class Document {
public:
  /** @brief Parse and classify all pages before publishing an accepted document.
   * @param bytes Owning PDF source moved into the document, at most maxFileBytes.
   * @param limits Positive, finite resource limits.
   * @param stop Cooperative cancellation between bounded parser steps.
   * @return Immutable accepted document with fully classified page resources.
   * Throws Error for corrupt, unsupported, over-limit or cancelled input.
   * std::bad_alloc propagates. No filesystem, network or process action occurs.
   * Optional image encodings are classified at open; absence of a needed
   * render-time decoder is reported before pixel admission.
   */
  static Document open(std::vector<std::uint8_t> bytes, Limits limits = {}, std::stop_token stop = {});
  /** @brief Open a document with optional Flate support for non-image streams.
   * @param bytes Owning PDF source moved into the document.
   * @param limits Positive resource caps as for open().
   * @param stop Cooperative cancellation between bounded parser steps.
   * @param inflate Synchronous callback, never retained. Exceptions propagate.
   * @return Immutable document. Unsupported streams require a compatible engine.
   */
  static Document open(std::vector<std::uint8_t> bytes, Limits limits, std::stop_token stop, const Inflate &inflate);
  /** @return Local outline entries borrowed for the lifetime of the document. */
  std::span<const Bookmark> outline() const noexcept;
  /** @param index Checked zero-based page index.
   * @return Borrowed UTF-8 in content order. No OCR or layout reconstruction is performed.
   * Throws Error for an invalid index.
   */
  const std::string &pageText(std::size_t index) const;
  /** @return Geometry borrowed while this document or one of its copies lives. */
  std::span<const PageInfo> pages() const noexcept;
  /** @return Decoded PDF Title with collapsed control whitespace, or empty text, borrowed as pages(). */
  const std::string &title() const noexcept;
  /** @brief Render a classified page to an explicitly selected raster size.
   * @param index Checked zero-based page index.
   * @param width Positive output width after page rotation, at most INT32_MAX.
   * @param height Positive output height after page rotation, at most INT32_MAX.
   * @param decode Optional JPEG/Flate image decoder, synchronous and borrowed.
   * @param admit Optional output-byte admission, called exactly once before allocation.
   * @param stop Cooperative cancellation between raster rows.
   * @return Complete owning RGB24 image with top-down rows and no retained alias.
   * Throws Error or a callback exception. Missing decoders are reported before
   * admit. Decoding starts after successful admission. Decoder samples have a
   * separate maxDecodedBytes limit. This API is
   * not a process RSS limit.
   */
  Image renderPage(std::size_t index, std::size_t width, std::size_t height, const DecodeImage &decode = {},
                   const AdmitPixels &admit = {}, std::stop_token stop = {}) const;

private:
  struct Impl;
  explicit Document(std::shared_ptr<const Impl> impl);
  std::shared_ptr<const Impl> impl_;
};

/** @brief Immutable PDF index for explicit on-demand rendering.
 * Opening verifies the page tree and local destinations. Content and embedded
 * fonts are compiled per request. A later page may be unsupported. Use
 * Document::open when selecting an engine requires eager page classification.
 * Concurrent calls own their scratch state and never update this index.
 */
class IndexedDocument {
public:
  /** @brief Build an index without retaining page drawing programs.
   * @param bytes Owning PDF source moved into the index.
   * @param limits Source, page and index limits. Compilation and rendering each
   * receive fresh work and syntax budgets for the requested page.
   * @param stop Cooperative cancellation between bounded parser steps.
   * @param inflate Synchronous expansion for the index only. Never retained.
   * @return Immutable document or an Error for unsupported, invalid, cancelled
   * or over-limit input. Allocation and callback exceptions propagate.
   */
  static IndexedDocument open(std::vector<std::uint8_t> bytes, Limits limits = {}, std::stop_token stop = {},
                              const Inflate &inflate = {});
  /** @return Indexed geometry borrowed for the lifetime of an owning document copy. */
  std::span<const PageInfo> pages() const noexcept;
  /** @return Local outline entries with the same lifetime as pages(). */
  std::span<const Bookmark> outline() const noexcept;
  /** @return Decoded PDF Title with the same lifetime as pages(). */
  const std::string &title() const noexcept;
  /** @brief Extract text without retaining a page or its fonts.
   * @param index Checked zero-based page index.
   * @param inflate Borrowed expansion callback for this page only.
   * @param stop Cooperative cancellation during compilation.
   * @return Owning UTF-8 in content order. Page or callback errors propagate.
   */
  std::string pageText(std::size_t index, const Inflate &inflate = {}, std::stop_token stop = {}) const;
  /** @brief Compile and render one page, releasing temporary data on return.
   * @param index Checked zero-based page index.
   * @param width Output width after rotation, in pixels.
   * @param height Output height after rotation, in pixels.
   * @param inflate Borrowed expansion callback for the page program and fonts.
   * @param decode Borrowed image decoder, called only after admission.
   * @param admit Optional output-byte admission before raster allocation.
   * @param stop Cooperative cancellation during compilation and rendering.
   * @return Owning RGB24 raster. No callback is retained. Page errors and
   * callback exceptions propagate without publishing a partial image.
   */
  Image renderPage(std::size_t index, std::size_t width, std::size_t height, const Inflate &inflate = {},
                   const DecodeImage &decode = {}, const AdmitPixels &admit = {}, std::stop_token stop = {}) const;

private:
  struct Impl;
  explicit IndexedDocument(std::shared_ptr<const Impl> impl);
  std::shared_ptr<const Impl> impl_;
};
} // namespace reader_pdf
