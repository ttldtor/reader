// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "reader/document.hpp"
#include <cstdint>
#include <span>
#include <string>

namespace reader::formats {
/** @brief Owning normalized UTF-8 and effective standalone decoding facts. */
struct DecodedText {
  std::string text;      ///< Owning UTF-8 normalized to LF line endings.
  TextDecodingInfo info; ///< Effective codec and selection provenance, with no borrowed state.
};

/** @param bytes Borrowed complete file bytes.
 * @param encoding Explicit codec or automatic policy.
 * @param limits Input and normalized UTF-8 output bounds.
 * @param detection Finite automatic sampling/evidence settings; ignored by explicit/strict policies.
 * @return Owning normalized text and the codec/provenance actually used.
 * @throws TextEncodingError For ambiguous/invalid decoding; binary NUL and limits retain ReaderError.
 */
DecodedText decodeTextDetailed(std::span<const std::uint8_t> bytes, TextEncoding encoding, const Limits &limits,
                               const TextDetectionOptions &detection = {});
std::string decodeText(std::span<const std::uint8_t> bytes, TextEncoding encoding, const Limits &limits);
Document loadText(std::span<const std::uint8_t> bytes, const LoadOptions &options, const Limits &limits);
} // namespace reader::formats
