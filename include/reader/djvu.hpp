// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "page_source.hpp"

namespace reader {
inline constexpr int AUTO_DJVU_SUBSAMPLE = 0; ///< Choose a reduction that fits the output pixel bound.
inline constexpr int MIN_DJVU_SUBSAMPLE = 1;  ///< Full native source resolution.
inline constexpr int MAX_DJVU_SUBSAMPLE = 16; ///< Largest integer source reduction.

/** @brief Independent compressed-source, index and per-render decoder bounds. */
struct DjvuOptions {
  int subsample{AUTO_DJVU_SUBSAMPLE};            ///< Auto (0) or explicit integer source reduction, 1..16.
  std::size_t maxFileBytes{256 * 1024 * 1024};   ///< Owning compressed input bound; separate from RGB cache.
  std::size_t maxPages{100000};                  ///< Logical page/component admission bound.
  std::size_t maxMetadataBytes{8 * 1024 * 1024}; ///< Logical owning index/title/outline byte bound.
  std::size_t maxOutlineEntries{100000};         ///< Maximum visited authored bookmark nodes.
  std::size_t maxDecoderBytes{
    256 * 1024 * 1024}; ///< Per-call codec buffer storage; excludes allocator bookkeeping, source and final RGB.
  std::size_t maxDecodeWork{512 * 1024 * 1024};  ///< Per-call arithmetic/codec work units.
  std::size_t maxSourcePixels{64 * 1024 * 1024}; ///< Per-plane or mask native source pixel bound.
};

/** @brief Open an owning native DjVu fixed-page source without rendering pixels.
 * @param path Existing ordinary local file; symlinks/reparse points are rejected.
 * @param options Compressed input, metadata and per-render codec limits.
 * @return Immutable owning metadata and lazy independent worker rendering.
 * Opens single-page DJVU/PM44/BM44 and bundled DJVM. Indirect external-file
 * documents and unknown codecs fail explicitly. No external program, Rust,
 * WASM, script, remote resource or link action is executed.
 * Compressed bytes are retained as an owning bounded snapshot. Decoder scratch
 * bounds element storage, excluding STL allocator bookkeeping, final RGB/model cache and process RSS. Each render
 * owns its decoder state and cooperatively checks cancellation/work limits.
 * Source size/time stamps are checked before/after open/render; not cryptographic.
 * Throws ReaderError or std::bad_alloc; no partial source or raster is published.
 */
std::shared_ptr<const PageSource> openDjvu(const std::filesystem::path &path, DjvuOptions options = {});
} // namespace reader
