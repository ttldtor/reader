// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "plain_text.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace reader::formats {
namespace {
// Undefined legacy bytes use zero; NUL is rejected separately for every encoding.
constexpr std::array<std::uint16_t, 64> CP1251 = {
  0x0402, 0x0403, 0x201a, 0x0453, 0x201e, 0x2026, 0x2020, 0x2021, 0x20ac, 0x2030, 0x0409, 0x2039, 0x040a,
  0x040c, 0x040b, 0x040f, 0x0452, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0,      0x2122,
  0x0459, 0x203a, 0x045a, 0x045c, 0x045b, 0x045f, 0x00a0, 0x040e, 0x045e, 0x0408, 0x00a4, 0x0490, 0x00a6,
  0x00a7, 0x0401, 0x00a9, 0x0404, 0x00ab, 0x00ac, 0x00ad, 0x00ae, 0x0407, 0x00b0, 0x00b1, 0x0406, 0x0456,
  0x0491, 0x00b5, 0x00b6, 0x00b7, 0x0451, 0x2116, 0x0454, 0x00bb, 0x0458, 0x0405, 0x0455, 0x0457};
constexpr std::array<std::uint16_t, 32> CP1252 = {0x20ac, 0,      0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
                                                  0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017d, 0,
                                                  0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
                                                  0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0,      0x017e, 0x0178};

[[noreturn]] void invalidText() {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid text encoding or binary NUL");
}

void appendScalar(std::string &out, std::uint32_t cp, std::size_t limit) {
  if (cp == 0 || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
    invalidText();
  }

  const std::size_t count = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;

  if (out.size() > limit || count > limit - out.size()) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Decoded text exceeds the configured limit");
  }

  auto continuation = [&](unsigned shift) {
    out.push_back(static_cast<char>(0x80u | ((cp >> shift) & 0x3fu)));
  };

  if (count == 1) {
    out.push_back(static_cast<char>(cp));
  } else if (count == 2) {
    out.push_back(static_cast<char>(0xc0u | (cp >> 6)));
    continuation(0);
  } else if (count == 3) {
    out.push_back(static_cast<char>(0xe0u | (cp >> 12)));
    continuation(6);
    continuation(0);
  } else {
    out.push_back(static_cast<char>(0xf0u | (cp >> 18)));
    continuation(12);
    continuation(6);
    continuation(0);
  }
}

std::uint32_t readUtf8(std::span<const std::uint8_t> bytes, std::size_t &pos) {
  const auto first = bytes[pos++];
  std::uint32_t cp{};
  std::size_t count{};
  std::uint32_t minimum{};

  if (first < 0x80)
    return first;

  if (first >= 0xc2 && first <= 0xdf) {
    cp = first & 0x1f;
    count = 1;
    minimum = 0x80;
  } else if (first >= 0xe0 && first <= 0xef) {
    cp = first & 0x0f;
    count = 2;
    minimum = 0x800;
  } else if (first >= 0xf0 && first <= 0xf4) {
    cp = first & 0x07;
    count = 3;
    minimum = 0x10000;
  } else
    invalidText();

  if (count > bytes.size() - pos)
    invalidText();

  while (count--) {
    const auto next = bytes[pos++];

    if ((next & 0xc0) != 0x80)
      invalidText();

    cp = (cp << 6) | (next & 0x3f);
  }

  if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
    invalidText();

  return cp;
}

std::uint32_t readUtf16(std::span<const std::uint8_t> bytes, std::size_t &pos, bool little) {
  auto unit = [&]() -> std::uint32_t {
    if (bytes.size() - pos < 2)
      invalidText();

    const auto first = bytes[pos++];
    const auto second = bytes[pos++];

    return little ? first | (second << 8) : (first << 8) | second;
  };

  const auto first = unit();

  if (first >= 0xdc00 && first <= 0xdfff)
    invalidText();

  if (first < 0xd800 || first > 0xdbff)
    return first;

  const auto second = unit();

  if (second < 0xdc00 || second > 0xdfff)
    invalidText();

  return 0x10000 + ((first - 0xd800) << 10) + (second - 0xdc00);
}

bool blank(std::string_view line) {
  return std::ranges::all_of(line, [](char ch) {
    return ch == ' ' || ch == '\t';
  });
}

void addBlock(Document &document, std::string text, bool pre, const Limits &limits) {
  if (text.size() > limits.maxTextParagraphBytes) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Text paragraph exceeds the configured limit");
  }

  if (document.blocks.size() >= limits.maxBlocks) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Document blocks exceed the configured limit");
  }

  Paragraph paragraph;

  paragraph.preformatted = pre;

  if (!text.empty())
    paragraph.spans.push_back(Span{std::move(text)});

  document.blocks.emplace_back(std::move(paragraph));
}
} // namespace

std::string decodeText(std::span<const std::uint8_t> bytes, TextEncoding encoding, const Limits &limits) {
  switch (encoding) {
  case TextEncoding::AUTO:
  case TextEncoding::UTF8:
  case TextEncoding::UTF16_LE:
  case TextEncoding::UTF16_BE:
  case TextEncoding::WINDOWS_1251:
  case TextEncoding::WINDOWS_1252:
    break;
  default:
    invalidText();
  }

  if (bytes.size() > limits.maxFileBytes) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Text file exceeds the configured limit");
  }

  TextEncoding bom = TextEncoding::AUTO;
  std::size_t pos{};

  if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) {
    bom = TextEncoding::UTF8;
    pos = 3;
  } else if (bytes.size() >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe) {
    bom = TextEncoding::UTF16_LE;
    pos = 2;
  } else if (bytes.size() >= 2 && bytes[0] == 0xfe && bytes[1] == 0xff) {
    bom = TextEncoding::UTF16_BE;
    pos = 2;
  }

  if (bom != TextEncoding::AUTO && encoding != TextEncoding::AUTO && encoding != bom)
    invalidText();

  if (encoding == TextEncoding::AUTO)
    encoding = bom == TextEncoding::AUTO ? TextEncoding::UTF8 : bom;

  std::string output;
  bool previousCr{};

  while (pos < bytes.size()) {
    std::uint32_t cp{};

    if (encoding == TextEncoding::UTF8)
      cp = readUtf8(bytes, pos);
    else if (encoding == TextEncoding::UTF16_LE || encoding == TextEncoding::UTF16_BE)
      cp = readUtf16(bytes, pos, encoding == TextEncoding::UTF16_LE);
    else {
      const auto byte = bytes[pos++];

      if (encoding == TextEncoding::WINDOWS_1251)
        cp = byte < 0x80 ? byte : byte < 0xc0 ? CP1251[byte - 0x80] : 0x0410 + byte - 0xc0;
      else if (encoding == TextEncoding::WINDOWS_1252)
        cp = byte < 0x80 || byte >= 0xa0 ? byte : CP1252[byte - 0x80];
      else
        invalidText();
    }

    if (cp == '\n' && previousCr) {
      previousCr = false;

      continue;
    }

    previousCr = cp == '\r';
    appendScalar(output, previousCr ? '\n' : cp, limits.maxExpandedBytes);
  }

  return output;
}

Document loadText(std::span<const std::uint8_t> bytes, const LoadOptions &options, const Limits &limits) {
  if (options.textMode != TextMode::REFLOW && options.textMode != TextMode::LITERAL) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid text mode");
  }

  auto text = decodeText(bytes, options.textEncoding, limits);
  Document document;

  document.format = BookFormat::TEXT;

  std::string paragraph;
  std::size_t start{};

  while (start < text.size()) {
    const auto end = text.find('\n', start);
    const auto line = std::string_view(text).substr(start, end == std::string::npos ? end : end - start);

    if (options.textMode == TextMode::LITERAL) {
      if (line.size() > limits.maxTextParagraphBytes) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Text paragraph exceeds the configured limit");
      }

      addBlock(document, std::string(line), true, limits);
    } else if (blank(line)) {
      if (!paragraph.empty()) {
        addBlock(document, std::move(paragraph), false, limits);
        paragraph.clear();
      }
    } else {
      const auto first = line.find_first_not_of(" \t");
      const auto last = line.find_last_not_of(" \t");
      const auto part = line.substr(first, last - first + 1);
      const std::size_t separator = paragraph.empty() ? 0 : 1;

      if (paragraph.size() > limits.maxTextParagraphBytes ||
          separator > limits.maxTextParagraphBytes - paragraph.size() ||
          part.size() > limits.maxTextParagraphBytes - paragraph.size() - separator) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Text paragraph exceeds the configured limit");
      }

      if (separator)
        paragraph.push_back(' ');

      paragraph.append(part);
    }

    if (end == std::string::npos)
      break;

    start = end + 1;
  }

  if (!paragraph.empty())
    addBlock(document, std::move(paragraph), false, limits);

  if (document.blocks.empty())
    addBlock(document, {}, options.textMode == TextMode::LITERAL, limits);

  return document;
}
} // namespace reader::formats
