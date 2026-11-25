// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "code_styles.hpp"
#include <unordered_map>

namespace reader::formats {
class MarkupNode;
struct MarkupOptions;

// Node identities borrow the caller's retained DOM; specified style values are owned.
using PreparedStyles = std::unordered_map<const void *, CodeStyle>;

// Read optional author CSS and evaluate before publishing any styled paragraphs.
// Unsupported/over-budget CSS falls back as a whole to semantic markup. Resource
// callbacks and structural DOM errors still propagate; no callback is retained.
PreparedStyles prepareMarkupStyles(MarkupNode root, MarkupNode body, const MarkupOptions &options);
} // namespace reader::formats
