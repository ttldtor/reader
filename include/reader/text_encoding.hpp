// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string_view>

namespace reader {
/** @brief Standalone text policy or explicit byte encoding; existing persistence IDs remain stable. */
enum class TextEncoding {
  AUTO,           ///< BOM, validated UTF-8, or a reliable validated heuristic result.
  UTF8,           ///< Strict UTF-8; an optional BOM must agree.
  UTF16_LE,       ///< Strict little-endian UTF-16.
  UTF16_BE,       ///< Strict big-endian UTF-16.
  WINDOWS_1251,   ///< Windows Cyrillic, preserving undefined-byte errors.
  WINDOWS_1252,   ///< Windows Western, preserving undefined-byte errors.
  CP866,          ///< DOS Cyrillic.
  KOI8_R,         ///< KOI8-R Cyrillic.
  STRICT_AUTO,    ///< Unicode BOM or strict UTF-8, without statistical detection.
  UTF32_LE,       ///< Strict little-endian UTF-32.
  UTF32_BE,       ///< Strict big-endian UTF-32.
  WINDOWS_1250,   ///< Windows Central European.
  WINDOWS_1253,   ///< Windows Greek.
  WINDOWS_1254,   ///< Windows Turkish.
  WINDOWS_1255,   ///< Windows Hebrew.
  WINDOWS_1256,   ///< Windows Arabic.
  WINDOWS_1257,   ///< Windows Baltic.
  WINDOWS_1258,   ///< Windows Vietnamese.
  WINDOWS_874,    ///< Windows Thai.
  ISO_8859_1,     ///< True ISO Latin-1, not the WHATWG Windows-1252 alias.
  ISO_8859_2,     ///< ISO Central European.
  ISO_8859_3,     ///< ISO South European.
  ISO_8859_4,     ///< ISO North European.
  ISO_8859_5,     ///< ISO Cyrillic.
  ISO_8859_6,     ///< ISO Arabic.
  ISO_8859_7,     ///< ISO Greek.
  ISO_8859_8,     ///< ISO Hebrew byte mapping; visual reordering is not performed.
  ISO_8859_10,    ///< ISO Nordic.
  ISO_8859_13,    ///< ISO Baltic.
  ISO_8859_14,    ///< ISO Celtic.
  ISO_8859_15,    ///< ISO Latin-9.
  ISO_8859_16,    ///< ISO South-Eastern European.
  KOI8_U,         ///< KOI8-U Ukrainian.
  MACINTOSH,      ///< Macintosh Roman.
  X_MAC_CYRILLIC, ///< Macintosh Cyrillic.
  SHIFT_JIS,      ///< WHATWG Shift_JIS.
  GBK,            ///< WHATWG GBK.
  GB18030,        ///< WHATWG GB18030.
  BIG5,           ///< WHATWG Big5.
  EUC_JP,         ///< WHATWG EUC-JP.
  EUC_KR,         ///< WHATWG EUC-KR.
  ISO_2022_JP     ///< Stateful WHATWG ISO-2022-JP; explicit selection is supported.
};

/** @brief Finite sampling/evidence policy, independent of the loader's file/output bounds. */
struct TextDetectionOptions {
  std::size_t maxSampleBytes{128 * 1024}; ///< Positive maximum contiguous detector sample bytes.
  std::size_t minNonAsciiBytes{16};       ///< Minimum high-byte evidence required for statistical legacy selection.
};

/** @brief Why the chosen standalone byte encoding is known or inferred. */
enum class TextEncodingOrigin {
  EXPLICIT,       ///< The caller selected the codec.
  BOM,            ///< A recognized Unicode byte order mark selected the codec.
  UTF8_VALIDATED, ///< Automatic input passed complete strict UTF-8 validation.
  DETECTED        ///< A heuristic candidate passed complete strict conversion and text-quality checks.
};

/** @brief Effective decoding facts; no input bytes or parser references are retained. */
struct TextDecodingInfo {
  TextEncoding encoding{TextEncoding::UTF8};                     ///< Effective codec, never an automatic policy.
  TextEncodingOrigin origin{TextEncodingOrigin::UTF8_VALIDATED}; ///< Selection provenance.
};

/** @brief Stable codec identity with process-lifetime ASCII CLI and UI captions. */
struct TextEncodingInfo {
  TextEncoding encoding;  ///< Explicit codec, excluding AUTO/STRICT_AUTO policies.
  std::string_view name;  ///< Canonical lowercase CLI/persistence name.
  std::string_view label; ///< Human-readable English caption.
};

/** @return Process-lifetime registry of explicit codecs; the borrowed span never changes. */
std::span<const TextEncodingInfo> textEncodings() noexcept;
/** @param name Canonical name or documented ASCII alias; case and surrounding whitespace are ignored.
 * @return Matching codec/policy, or no value for an unknown name.
 */
std::optional<TextEncoding> parseTextEncoding(std::string_view name) noexcept;
/** @param encoding Codec or automatic policy.
 * @return Process-lifetime canonical name, or "unknown" for an invalid value.
 */
std::string_view textEncodingName(TextEncoding encoding) noexcept;
} // namespace reader
