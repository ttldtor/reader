// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "reader/document.hpp"
#include <optional>
#include <span>

namespace reader::formats {
/** @brief Bounded detector evidence; reliability is a library decision, not a probability percentage. */
struct TextEncodingGuess {
  std::optional<TextEncoding> encoding;
  bool reliable{};
  std::size_t bytesExamined{};
};

/** @brief Look for strong BOM-less UTF-16/32 lane structure before raw NUL rejection.
 * @param bytes Borrowed complete file bytes.
 * @param options Positive finite sampling bounds.
 * @return Candidate requiring full strict conversion/quality validation, or no strong pattern.
 */
std::optional<TextEncoding> detectUnicodeTextEncoding(std::span<const std::uint8_t> bytes,
                                                      const TextDetectionOptions &options);
/** @brief Probe a finite contiguous sample without locale, URL or language hints.
 * @param bytes Borrowed complete file bytes; no file/terminal I/O.
 * @param options Sampling and evidence bounds.
 * @return Candidate and reliability evidence; no mutation or global flag changes.
 */
TextEncodingGuess guessLegacyTextEncoding(std::span<const std::uint8_t> bytes, const TextDetectionOptions &options);
} // namespace reader::formats
