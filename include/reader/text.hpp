// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "document.hpp"
#include <string>
#include <string_view>

namespace reader {
/** @param text UTF-8 to sanitize. @return Printable UTF-8 with terminal controls replaced.
 * Invalid UTF-8 or text beyond the segmentation limit throws ReaderError.
 */
std::string sanitizeText(std::string_view text);
/** @param text UTF-8 source span. @return Sanitized text retaining authored LF and TAB. */
std::string sanitizePreformattedText(std::string_view text);
/** @param paragraph Borrowed source paragraph, sanitized independently per span.
 * @return Owning canonical UTF-8; PRE retains LF/TAB, other terminal controls become spaces.
 * Invalid UTF-8 throws ReaderError, including a scalar split across spans.
 * Graphemes may span style boundaries. No screen rows are constructed.
 */
std::string paragraphLayoutText(const Paragraph &paragraph);
} // namespace reader
