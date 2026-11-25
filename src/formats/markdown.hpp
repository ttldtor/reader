// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/document.hpp"
#include <string_view>

namespace reader::formats {
/** @param validatedUtf8 Strict UTF-8 with normalized LF, borrowed only during this call.
 * @param limits Logical output, paragraph, block and anchor bounds; not a parser RSS cap.
 * @return Fully owning Markdown book with deferred image URI strings and no resources.
 * No filesystem/network access occurs. Throws ReaderError on limit/parser failure;
 * allocation failures remain std::bad_alloc. No partial document is returned.
 */
Document loadMarkdown(std::string_view validatedUtf8, const Limits &limits);
} // namespace reader::formats
