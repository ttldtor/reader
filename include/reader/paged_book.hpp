// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "comic.hpp"
#include "djvu.hpp"
#include "pdf.hpp"

namespace reader {
/** @brief Recognize supported fixed-page sources by signatures before extension hints.
 * Performs bounded header/package metadata I/O; never renders pages.
 * Throws ReaderError for unreadable/corrupt recognized containers.
 */
bool isPagedPath(const std::filesystem::path &path);

/** @brief Open a native PDF/DjVu, comic archive or image directory with owning metadata.
 * Source signatures override misleading extensions; no page images are eagerly loaded.
 * Throws ReaderError for unsupported/invalid sources, resource limits or I/O.
 */
std::shared_ptr<const PageSource> openPagedBook(const std::filesystem::path &path, ComicLimits comics = {},
                                                PdfOptions pdf = {}, DjvuOptions djvu = {});
} // namespace reader
