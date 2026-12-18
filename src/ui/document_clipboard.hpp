// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <string_view>

namespace reader {
/** @brief Result of an explicit document-path clipboard command. */
enum class PathCopyResult {
  COPIED,      ///< The native clipboard accepted the entire UTF-8 path.
  UNAVAILABLE, ///< No native clipboard adapter is available on this platform.
  FAILED       ///< The clipboard is busy or conversion/allocation/native access failed.
};

/** @brief Copy a bounded document path without writing to the terminal stream.
 * @param utf8 Complete UTF-8 path, at most 128 KiB and without embedded NUL.
 * @return COPIED only after native ownership transfer; other platforms return
 * UNAVAILABLE so the UI can offer selection and the terminal's ordinary copy command.
 * No process is started. Windows uses a temporary message-only owner window and
 * one clipboard-open attempt; the caller invokes this on the UI thread.
 */
PathCopyResult copyDocumentPath(std::string_view utf8) noexcept;
} // namespace reader
