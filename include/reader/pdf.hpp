// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "page_source.hpp"

namespace reader {
inline constexpr int MIN_PDF_DPI = 36;      ///< Minimum fixed-page raster resolution.
inline constexpr int MAX_PDF_DPI = 300;     ///< Maximum fixed-page raster resolution.
inline constexpr int DEFAULT_PDF_DPI = 144; ///< Default pixels per PDF inch.

/** @brief PDF compatibility policy chosen before opening a document. */
enum class PdfEngine {
  PDFIUM,        ///< Use the existing full Reader PDF implementation.
  PREFER_NATIVE, ///< Try the native profile and use PDFium only for unsupported features at open.
  NATIVE_ONLY    ///< Reject other profiles without opening a PDFium document.
};

/** @brief Independent admission limits for native PDF metadata and page rendering. */
struct PdfOptions {
  int dpi{DEFAULT_PDF_DPI};                      ///< Fixed source resolution, 36..300 DPI; view zoom is separate.
  std::size_t maxFileBytes{512 * 1024 * 1024};   ///< Maximum file-backed PDF source length.
  std::size_t maxPages{100000};                  ///< Maximum indexed logical pages.
  std::size_t maxMetadataBytes{8 * 1024 * 1024}; ///< Logical owning/temporary metadata admission, not process RSS.
  std::size_t maxOutlineEntries{100000};         ///< Maximum visited PDF outline items, including invalid targets.
  PdfEngine engine{PdfEngine::PDFIUM};           ///< The native engine is opt-in.
  std::size_t maxIndexedBytes{128 * 1024 * 1024}; ///< Strict native index cap above 32 MiB, also bounded by maxFileBytes.
};

/** @brief Open an immutable native PDF page source without rasterizing its pages.
 * @param path Existing ordinary local PDF file; canonicalized and retained as owning metadata.
 * @param options Positive source/index bounds and source raster resolution.
 * @return Owning metadata, authored outline where present, and worker-side RGB rendering.
 * Up to 32 MiB the native engine classifies page content and local bookmarks at open.
 * Above that size, NATIVE_ONLY owns the source up to maxIndexedBytes and prepares
 * each requested page independently. Page-specific failures can occur at render.
 * PREFER_NATIVE requires eager classification and retains PDFium for large files.
 * It never retries a failed render, cancellation, invalid input or resource rejection with another engine.
 * PDFium calls are serialized process-wide. File callback state and the document outlive
 * every native call; metadata getters perform no I/O. Each page result owns its pixels.
 * Encrypted PDFs, including empty-password protection, are unsupported. No JavaScript,
 * XFA, external converter, embedded program or external link is executed by this adapter.
 * Source identity is checked before/after indexing and rendering; fingerprints are not
 * cryptographic. Native parser scratch memory is not covered by the RGB/model budget.
 * Cancellation is cooperative during progressive rendering and input callbacks; a native
 * page-parser call or blocked OS read cannot be forcibly interrupted.
 * Throws ReaderError for invalid/corrupt/unsupported/over-limit or unreadable data;
 * std::bad_alloc propagates. No archive/temp page file or terminal session is created.
 */
std::shared_ptr<const PageSource> openPdf(const std::filesystem::path &path, PdfOptions options = {});
} // namespace reader
