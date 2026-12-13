// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "reader/text_encoding.hpp"

#include <array>

namespace reader {
namespace {
constexpr std::array ENCODINGS{
  TextEncodingInfo{TextEncoding::UTF8, "utf-8", "UTF-8"},
  TextEncodingInfo{TextEncoding::UTF16_LE, "utf-16le", "UTF-16 little-endian"},
  TextEncodingInfo{TextEncoding::UTF16_BE, "utf-16be", "UTF-16 big-endian"},
  TextEncodingInfo{TextEncoding::WINDOWS_1251, "windows-1251", "Windows-1251 (Cyrillic)"},
  TextEncodingInfo{TextEncoding::WINDOWS_1252, "windows-1252", "Windows-1252 (Western)"},
  TextEncodingInfo{TextEncoding::CP866, "cp866", "CP866 (DOS Cyrillic)"},
  TextEncodingInfo{TextEncoding::KOI8_R, "koi8-r", "KOI8-R (Cyrillic)"},
  TextEncodingInfo{TextEncoding::UTF32_LE, "utf-32le", "UTF-32 little-endian"},
  TextEncodingInfo{TextEncoding::UTF32_BE, "utf-32be", "UTF-32 big-endian"},
  TextEncodingInfo{TextEncoding::WINDOWS_1250, "windows-1250", "Windows-1250 (Central European)"},
  TextEncodingInfo{TextEncoding::WINDOWS_1253, "windows-1253", "Windows-1253 (Greek)"},
  TextEncodingInfo{TextEncoding::WINDOWS_1254, "windows-1254", "Windows-1254 (Turkish)"},
  TextEncodingInfo{TextEncoding::WINDOWS_1255, "windows-1255", "Windows-1255 (Hebrew)"},
  TextEncodingInfo{TextEncoding::WINDOWS_1256, "windows-1256", "Windows-1256 (Arabic)"},
  TextEncodingInfo{TextEncoding::WINDOWS_1257, "windows-1257", "Windows-1257 (Baltic)"},
  TextEncodingInfo{TextEncoding::WINDOWS_1258, "windows-1258", "Windows-1258 (Vietnamese)"},
  TextEncodingInfo{TextEncoding::WINDOWS_874, "windows-874", "Windows-874 (Thai)"},
  TextEncodingInfo{TextEncoding::ISO_8859_1, "iso-8859-1", "ISO-8859-1 (Latin-1)"},
  TextEncodingInfo{TextEncoding::ISO_8859_2, "iso-8859-2", "ISO-8859-2 (Central European)"},
  TextEncodingInfo{TextEncoding::ISO_8859_3, "iso-8859-3", "ISO-8859-3 (South European)"},
  TextEncodingInfo{TextEncoding::ISO_8859_4, "iso-8859-4", "ISO-8859-4 (North European)"},
  TextEncodingInfo{TextEncoding::ISO_8859_5, "iso-8859-5", "ISO-8859-5 (Cyrillic)"},
  TextEncodingInfo{TextEncoding::ISO_8859_6, "iso-8859-6", "ISO-8859-6 (Arabic)"},
  TextEncodingInfo{TextEncoding::ISO_8859_7, "iso-8859-7", "ISO-8859-7 (Greek)"},
  TextEncodingInfo{TextEncoding::ISO_8859_8, "iso-8859-8", "ISO-8859-8 (Hebrew)"},
  TextEncodingInfo{TextEncoding::ISO_8859_10, "iso-8859-10", "ISO-8859-10 (Nordic)"},
  TextEncodingInfo{TextEncoding::ISO_8859_13, "iso-8859-13", "ISO-8859-13 (Baltic)"},
  TextEncodingInfo{TextEncoding::ISO_8859_14, "iso-8859-14", "ISO-8859-14 (Celtic)"},
  TextEncodingInfo{TextEncoding::ISO_8859_15, "iso-8859-15", "ISO-8859-15 (Latin-9)"},
  TextEncodingInfo{TextEncoding::ISO_8859_16, "iso-8859-16", "ISO-8859-16 (South-Eastern European)"},
  TextEncodingInfo{TextEncoding::KOI8_U, "koi8-u", "KOI8-U (Ukrainian)"},
  TextEncodingInfo{TextEncoding::MACINTOSH, "macintosh", "Macintosh Roman"},
  TextEncodingInfo{TextEncoding::X_MAC_CYRILLIC, "x-mac-cyrillic", "Macintosh Cyrillic"},
  TextEncodingInfo{TextEncoding::SHIFT_JIS, "shift-jis", "Shift_JIS (Japanese)"},
  TextEncodingInfo{TextEncoding::GBK, "gbk", "GBK (Simplified Chinese)"},
  TextEncodingInfo{TextEncoding::GB18030, "gb18030", "GB18030 (Chinese)"},
  TextEncodingInfo{TextEncoding::BIG5, "big5", "Big5 (Traditional Chinese)"},
  TextEncodingInfo{TextEncoding::EUC_JP, "euc-jp", "EUC-JP (Japanese)"},
  TextEncodingInfo{TextEncoding::EUC_KR, "euc-kr", "EUC-KR (Korean)"},
  TextEncodingInfo{TextEncoding::ISO_2022_JP, "iso-2022-jp", "ISO-2022-JP (Japanese)"}};

struct Alias {
  std::string_view name;
  TextEncoding encoding;
};

constexpr std::array ALIASES{Alias{"strict-auto", TextEncoding::STRICT_AUTO},
                             Alias{"cp1250", TextEncoding::WINDOWS_1250},
                             Alias{"cp1251", TextEncoding::WINDOWS_1251},
                             Alias{"cp1252", TextEncoding::WINDOWS_1252},
                             Alias{"cp1253", TextEncoding::WINDOWS_1253},
                             Alias{"cp1254", TextEncoding::WINDOWS_1254},
                             Alias{"cp1255", TextEncoding::WINDOWS_1255},
                             Alias{"cp1256", TextEncoding::WINDOWS_1256},
                             Alias{"cp1257", TextEncoding::WINDOWS_1257},
                             Alias{"cp1258", TextEncoding::WINDOWS_1258},
                             Alias{"cp874", TextEncoding::WINDOWS_874},
                             Alias{"ibm866", TextEncoding::CP866},
                             Alias{"866", TextEncoding::CP866},
                             Alias{"latin1", TextEncoding::ISO_8859_1},
                             Alias{"latin2", TextEncoding::ISO_8859_2},
                             Alias{"latin9", TextEncoding::ISO_8859_15},
                             Alias{"mac-roman", TextEncoding::MACINTOSH},
                             Alias{"mac-cyrillic", TextEncoding::X_MAC_CYRILLIC},
                             Alias{"sjis", TextEncoding::SHIFT_JIS},
                             Alias{"windows-31j", TextEncoding::SHIFT_JIS},
                             Alias{"cp932", TextEncoding::SHIFT_JIS},
                             Alias{"gb2312", TextEncoding::GBK},
                             Alias{"cp936", TextEncoding::GBK},
                             Alias{"cp949", TextEncoding::EUC_KR},
                             Alias{"cp950", TextEncoding::BIG5},
                             Alias{"iso-8859-8-i", TextEncoding::ISO_8859_8}};

bool whitespace(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

std::string_view trim(std::string_view value) noexcept {
  while (!value.empty() && whitespace(value.front()))
    value.remove_prefix(1);
  while (!value.empty() && whitespace(value.back()))
    value.remove_suffix(1);

  return value;
}

bool equivalent(std::string_view left, std::string_view right) noexcept {
  const auto next = [](std::string_view &value) {
    while (!value.empty() && (value.front() == '-' || value.front() == '_'))
      value.remove_prefix(1);
    if (value.empty())
      return char{};

    const auto c = value.front();
    value.remove_prefix(1);

    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  };

  for (;;) {
    const auto a = next(left);
    const auto b = next(right);

    if (a != b)
      return false;
    if (a == 0)
      return left.empty() && right.empty();
  }
}
} // namespace

std::span<const TextEncodingInfo> textEncodings() noexcept {
  return ENCODINGS;
}

std::optional<TextEncoding> parseTextEncoding(std::string_view name) noexcept {
  name = trim(name);
  if (name.empty() || name.find('\0') != std::string_view::npos)
    return {};
  if (equivalent(name, "auto"))
    return TextEncoding::AUTO;
  if (equivalent(name, "strict"))
    return TextEncoding::STRICT_AUTO;

  for (const auto &entry : ENCODINGS) {
    if (equivalent(name, entry.name))
      return entry.encoding;
  }
  for (const auto &entry : ALIASES) {
    if (equivalent(name, entry.name))
      return entry.encoding;
  }

  return {};
}

std::string_view textEncodingName(TextEncoding encoding) noexcept {
  if (encoding == TextEncoding::AUTO)
    return "auto";
  if (encoding == TextEncoding::STRICT_AUTO)
    return "strict";
  for (const auto &entry : ENCODINGS) {
    if (entry.encoding == encoding)
      return entry.name;
  }

  return "unknown";
}
} // namespace reader
