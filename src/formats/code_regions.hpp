// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <unordered_map>

namespace reader::formats {
class BlockWriter;
class MarkupNode;

// Keys borrow nodes from the caller's retained DOM; group numbers are owned values.
using InferredCodeRegions = std::unordered_map<const void *, std::size_t>;

/**
 * Conservatively infer balanced Ruby definitions in adjacent source paragraphs.
 * @param root Root of the retained DOM. The caller must already have established
 * unambiguous Ruby-book context; this function does not infer a book's language.
 * @param writer Allocates group numbers only after a complete range validates.
 * @return Paragraph identities and their group numbers, valid only during the
 * same DOM lifetime. No DOM references or text views are retained elsewhere.
 *
 * Unsupported syntax and exhausted inference budgets stop inference safely.
 * Allocation and writer exceptions propagate. The DOM and paragraph text are
 * never modified, and no writer output is emitted.
 */
InferredCodeRegions inferRubyParagraphRegions(MarkupNode root, BlockWriter &writer);
} // namespace reader::formats
