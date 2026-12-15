// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "document.hpp"
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>

namespace reader {
/** @brief Recognize a standalone source filename and return its retained syntax language hint.
 * Matching is ASCII case-insensitive and considers only the filename: explicit source names
 * such as CMakeLists.txt, Makefile and Dockerfile are checked before source extensions.
 * Existing book extensions (including .txt, .md and .html) are not treated as source unless
 * an explicit source filename matches. The function never accesses the filesystem.
 * @param path Local or virtual path; only its final filename component is inspected.
 * @return Canonical language identifier from codeLanguages(), including "plain"
 * for a recognized source suffix shared by multiple languages. An explicit code
 * language override can replace that filename hint. Returns an empty view when unrecognized.
 */
std::string_view sourceLanguageForPath(const std::filesystem::path &path);

/** @brief Enumerate source suffixes for file chooser filters without duplicating loader mappings.
 * Named files without these suffixes remain recognizable by sourceLanguageForPath().
 * @return Immutable static suffix views, including the leading dot; performs no allocation or I/O.
 */
std::span<const std::string_view> sourceFileSuffixes() noexcept;

/** @brief Decode and load standalone source text through the existing literal text path.
 * Uses the shared decoder, strict encoding policy, binary NUL safeguards, paragraph/block
 * caps and literal line preservation; every logical source line becomes one preformatted
 * block and all blocks share one nonzero codeGroup for highlightCode(). The retained
 * language hint is marked as filename-derived, so an explicit SyntaxOptions::language
 * override wins only over filename hints while author-declared book hints keep precedence.
 * This layer never evaluates code, resolves resources or spawns tools.
 * @param bytes Complete local source bytes; no view escapes the returned owning document.
 * @param options Text decoding/detection choices. textMode is validated but source lines are
 * always literal and TextLayoutInfo reports non-automatic LITERAL mode.
 * @param limits Existing file, expanded-content, paragraph and block limits.
 * @param languageHint Canonical language name or alias for the whole source file; empty
 * leaves inference to highlightCode(). Unknown nonempty hints throw ReaderError(INVALID_DOCUMENT).
 * @return Owning SOURCE document with literal text blocks, decoding provenance and retained hint;
 * throws TextEncodingError for malformed text, ReaderError for NUL/limits/options and std::bad_alloc.
 */
Document loadSourceText(std::span<const std::uint8_t> bytes, const LoadOptions &options, const Limits &limits,
                        std::string_view languageHint = {});
} // namespace reader
