// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "plain_text.hpp"
#include "text_detection.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>
#include <lexbor/encoding/encoding.h>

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

constexpr std::array<std::uint16_t, 128> CP866 = {
  0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,
  0x0418, 0x0419, 0x041a, 0x041b, 0x041c, 0x041d, 0x041e, 0x041f,
  0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427,
  0x0428, 0x0429, 0x042a, 0x042b, 0x042c, 0x042d, 0x042e, 0x042f,
  0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437,
  0x0438, 0x0439, 0x043a, 0x043b, 0x043c, 0x043d, 0x043e, 0x043f,
  0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
  0x2555, 0x2563, 0x2551, 0x2557, 0x255d, 0x255c, 0x255b, 0x2510,
  0x2514, 0x2534, 0x252c, 0x251c, 0x2500, 0x253c, 0x255e, 0x255f,
  0x255a, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256c, 0x2567,
  0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256b,
  0x256a, 0x2518, 0x250c, 0x2588, 0x2584, 0x258c, 0x2590, 0x2580,
  0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447,
  0x0448, 0x0449, 0x044a, 0x044b, 0x044c, 0x044d, 0x044e, 0x044f,
  0x0401, 0x0451, 0x0404, 0x0454, 0x0407, 0x0457, 0x040e, 0x045e,
  0x00b0, 0x2219, 0x00b7, 0x221a, 0x2116, 0x00a4, 0x25a0, 0x00a0
};

constexpr std::array<std::uint16_t, 128> KOI8_R = {
  0x2500, 0x2502, 0x250c, 0x2510, 0x2514, 0x2518, 0x251c, 0x2524,
  0x252c, 0x2534, 0x253c, 0x2580, 0x2584, 0x2588, 0x258c, 0x2590,
  0x2591, 0x2592, 0x2593, 0x2320, 0x25a0, 0x2219, 0x221a, 0x2248,
  0x2264, 0x2265, 0x00a0, 0x2321, 0x00b0, 0x00b2, 0x00b7, 0x00f7,
  0x2550, 0x2551, 0x2552, 0x0451, 0x2553, 0x2554, 0x2555, 0x2556,
  0x2557, 0x2558, 0x2559, 0x255a, 0x255b, 0x255c, 0x255d, 0x255e,
  0x255f, 0x2560, 0x2561, 0x0401, 0x2562, 0x2563, 0x2564, 0x2565,
  0x2566, 0x2567, 0x2568, 0x2569, 0x256a, 0x256b, 0x256c, 0x00a9,
  0x044e, 0x0430, 0x0431, 0x0446, 0x0434, 0x0435, 0x0444, 0x0433,
  0x0445, 0x0438, 0x0439, 0x043a, 0x043b, 0x043c, 0x043d, 0x043e,
  0x043f, 0x044f, 0x0440, 0x0441, 0x0442, 0x0443, 0x0436, 0x0432,
  0x044c, 0x044b, 0x0437, 0x0448, 0x044d, 0x0449, 0x0447, 0x044a,
  0x042e, 0x0410, 0x0411, 0x0426, 0x0414, 0x0415, 0x0424, 0x0413,
  0x0425, 0x0418, 0x0419, 0x041a, 0x041b, 0x041c, 0x041d, 0x041e,
  0x041f, 0x042f, 0x0420, 0x0421, 0x0422, 0x0423, 0x0416, 0x0412,
  0x042c, 0x042b, 0x0417, 0x0428, 0x042d, 0x0429, 0x0427, 0x042a
};

[[noreturn]] void invalidText() {
  throw TextEncodingError("Invalid text encoding");
}

[[noreturn]] void binaryText() {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Text contains binary NUL");
}

void appendScalar(std::string &out, std::uint32_t cp, std::size_t limit) {
  if (cp == 0) {
    binaryText();
  }

  if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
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

namespace {
struct ByteOrderMark {
  TextEncoding encoding{TextEncoding::AUTO};
  std::size_t size{};
};

ByteOrderMark byteOrderMark(std::span<const std::uint8_t> bytes) {
  const auto starts = [&](std::initializer_list<std::uint8_t> prefix) {
    return bytes.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), bytes.begin());
  };

  if (starts({0xff, 0xfe, 0x00, 0x00}))
    return {TextEncoding::UTF32_LE, 4};

  if (starts({0x00, 0x00, 0xfe, 0xff}))
    return {TextEncoding::UTF32_BE, 4};

  if (starts({0xef, 0xbb, 0xbf}))
    return {TextEncoding::UTF8, 3};

  if (starts({0xff, 0xfe}))
    return {TextEncoding::UTF16_LE, 2};

  if (starts({0xfe, 0xff}))
    return {TextEncoding::UTF16_BE, 2};

  return {};
}

std::size_t codeUnitWidth(TextEncoding encoding) {
  if (encoding == TextEncoding::UTF16_LE || encoding == TextEncoding::UTF16_BE)
    return 2;

  if (encoding == TextEncoding::UTF32_LE || encoding == TextEncoding::UTF32_BE)
    return 4;

  return 1;
}

void rejectNul(std::span<const std::uint8_t> bytes, TextEncoding encoding) {
  const auto width = codeUnitWidth(encoding);

  for (std::size_t index = 0; width <= bytes.size() - index; index += width) {
    if (std::ranges::all_of(bytes.subspan(index, width), [](auto byte) {
          return byte == 0;
        }))
      binaryText();
  }
}

std::uint32_t readUtf32(std::span<const std::uint8_t> bytes, std::size_t &pos, bool little) {
  if (bytes.size() - pos < 4)
    invalidText();

  std::uint32_t cp{};

  for (unsigned index = 0; index < 4; ++index)
    cp |= static_cast<std::uint32_t>(bytes[pos++]) << (little ? index * 8 : (3 - index) * 8);

  return cp;
}

std::string decodeCodec(std::span<const std::uint8_t> bytes, TextEncoding encoding, const Limits &limits) {
  const auto bom = byteOrderMark(bytes);

  // The actual BOM owns the source width, even when the explicit codec conflicts.
  rejectNul(bytes.subspan(bom.size), bom.size == 0 ? encoding : bom.encoding);

  if (bom.size != 0 && bom.encoding != encoding)
    invalidText();

  bytes = bytes.subspan(bom.size);

  std::string output;
  bool previousCr{};

  const auto append = [&](std::uint32_t cp) {
    if (cp == '\n' && previousCr) {
      previousCr = false;

      return;
    }

    previousCr = cp == '\r';
    appendScalar(output, previousCr ? '\n' : cp, limits.maxExpandedBytes);
  };

  const bool direct = codeUnitWidth(encoding) != 1 || encoding == TextEncoding::UTF8 ||
                      encoding == TextEncoding::WINDOWS_1251 || encoding == TextEncoding::WINDOWS_1252 ||
                      encoding == TextEncoding::CP866 || encoding == TextEncoding::KOI8_R ||
                      encoding == TextEncoding::ISO_8859_1;

  if (direct) {
    std::size_t pos{};

    while (pos < bytes.size()) {
      std::uint32_t cp{};

      if (encoding == TextEncoding::UTF8)
        cp = readUtf8(bytes, pos);
      else if (encoding == TextEncoding::UTF16_LE || encoding == TextEncoding::UTF16_BE)
        cp = readUtf16(bytes, pos, encoding == TextEncoding::UTF16_LE);
      else if (encoding == TextEncoding::UTF32_LE || encoding == TextEncoding::UTF32_BE)
        cp = readUtf32(bytes, pos, encoding == TextEncoding::UTF32_LE);
      else {
        const auto byte = bytes[pos++];

        if (encoding == TextEncoding::WINDOWS_1251)
          cp = byte < 0x80 ? byte : byte < 0xc0 ? CP1251[byte - 0x80] : 0x0410 + byte - 0xc0;
        else if (encoding == TextEncoding::WINDOWS_1252)
          cp = byte < 0x80 || byte >= 0xa0 ? byte : CP1252[byte - 0x80];
        else if (encoding == TextEncoding::CP866)
          cp = byte < 0x80 ? byte : CP866[byte - 0x80];
        else if (encoding == TextEncoding::KOI8_R)
          cp = byte < 0x80 ? byte : KOI8_R[byte - 0x80];
        else
          cp = byte;

        if (cp == 0)
          invalidText();
      }

      append(cp);
    }

    return output;
  }

  const auto name = textEncodingName(encoding);
  const auto *codec = lxb_encoding_data_by_pre_name(reinterpret_cast<const lxb_char_t *>(name.data()), name.size());
  // Lexbor's single-byte decoders advance the input cursor past a high byte
  // before reporting SMALL_BUFFER, so an overfull output buffer would drop that
  // scalar. A 256-byte chunk emits at most its 256 scalars plus one extra scalar
  // for a Big5 lead byte carried from the previous chunk that completes a
  // two-scalar HKSCS pair. The 257-scalar output capacity covers that bound.
  constexpr std::size_t DECODE_CHUNK_BYTES = 256;
  constexpr std::size_t DECODE_BUFFER_SCALARS = DECODE_CHUNK_BYTES + 1;
  std::array<lxb_codepoint_t, DECODE_BUFFER_SCALARS> buffer{};
  lxb_encoding_decode_t context{};

  if (lxb_encoding_decode_init(&context, codec, buffer.data(), buffer.size()) != LXB_STATUS_OK)
    invalidText();

  // A null replacement is deliberate: malformed input must never become U+FFFD.
  if (!bytes.empty()) {
    const auto *cursor = reinterpret_cast<const lxb_char_t *>(bytes.data());
    const auto *end = cursor + bytes.size();

    for (;;) {
      const auto *before = cursor;
      const auto *chunkEnd = cursor + std::min<std::size_t>(static_cast<std::size_t>(end - cursor), DECODE_CHUNK_BYTES);

      lxb_encoding_decode_buf_set(&context, buffer.data(), buffer.size());

      const auto status = codec->decode(&context, &cursor, chunkEnd);

      for (std::size_t index = 0; index < context.buffer_used; ++index)
        append(buffer[index]);

      if (status == LXB_STATUS_SMALL_BUFFER) {
        if (before == cursor && context.buffer_used == 0)
          invalidText();

        // Big5 can consume a final pair and store both scalars in its context
        // before returning SMALL_BUFFER; finish() does not drain pending pairs.
        continue;
      }

      if ((status != LXB_STATUS_OK && status != LXB_STATUS_CONTINUE) || cursor != chunkEnd)
        invalidText();

      if (cursor == end)
        break;
    }
  }

  if (lxb_encoding_decode_finish(&context) != LXB_STATUS_OK)
    invalidText();

  return output;
}

bool textControl(std::uint32_t cp) {
  return (cp < 0x20 && cp != '\t' && cp != '\n' && cp != '\r' && cp != '\f' && cp != '\v') ||
         (cp >= 0x7f && cp <= 0x9f);
}

bool controlBearingText(std::string_view text) {
  const auto bytes = std::span(reinterpret_cast<const std::uint8_t *>(text.data()), text.size());
  std::size_t pos{};

  while (pos < bytes.size()) {
    if (textControl(readUtf8(bytes, pos)))
      return true;
  }

  return false;
}

bool plausibleDetectedText(std::string_view text) {
  const auto bytes = std::span(reinterpret_cast<const std::uint8_t *>(text.data()), text.size());
  std::size_t pos{}, scalars{}, suspicious{};

  while (pos < bytes.size()) {
    const auto cp = readUtf8(bytes, pos);

    ++scalars;

    if (textControl(cp) || cp == 0xfffd || (cp >= 0xfdd0 && cp <= 0xfdef) || (cp & 0xffff) >= 0xfffe)
      ++suspicious;
  }

  constexpr std::size_t MAX_SUSPICIOUS_PERCENT = 1;

  return suspicious <= scalars / (100 / MAX_SUSPICIOUS_PERCENT);
}

DecodedText detectedText(std::span<const std::uint8_t> bytes, TextEncoding encoding, const Limits &limits) {
  std::string text;

  try {
    text = decodeCodec(bytes, encoding, limits);
  } catch (const TextEncodingError &) {
    throw TextEncodingError("Detected encoding failed full-file validation; choose an encoding explicitly", encoding);
  }

  if (!plausibleDetectedText(text))
    throw TextEncodingError("Detected encoding does not produce plausible text; choose an encoding explicitly",
                            encoding);

  return {std::move(text), {encoding, TextEncodingOrigin::DETECTED}};
}
} // namespace

DecodedText decodeTextDetailed(std::span<const std::uint8_t> bytes, TextEncoding encoding, const Limits &limits,
                               const TextDetectionOptions &detection) {
  const bool automatic = encoding == TextEncoding::AUTO || encoding == TextEncoding::STRICT_AUTO;

  if (!automatic && textEncodingName(encoding) == "unknown")
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid text encoding option");

  if (bytes.size() > limits.maxFileBytes)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Text file exceeds the configured limit");

  if (!automatic)
    return {decodeCodec(bytes, encoding, limits), {encoding, TextEncodingOrigin::EXPLICIT}};

  const auto bom = byteOrderMark(bytes);

  if (bom.size != 0)
    return {decodeCodec(bytes, bom.encoding, limits), {bom.encoding, TextEncodingOrigin::BOM}};

  if (encoding == TextEncoding::STRICT_AUTO)
    return {decodeCodec(bytes, TextEncoding::UTF8, limits), {TextEncoding::UTF8, TextEncodingOrigin::UTF8_VALIDATED}};

  if (detection.maxSampleBytes == 0 ||
      detection.maxSampleBytes > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
      detection.minNonAsciiBytes == 0)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid text detection options");

  const bool containsNul = std::ranges::find(bytes, std::uint8_t{0}) != bytes.end();
  std::optional<std::string> utf8;

  // NUL is never admissible UTF-8 document text. Otherwise validate the entire
  // UTF-8 stream first, so a lane pattern cannot silently reinterpret valid text.
  if (!containsNul) {
    try {
      utf8 = decodeCodec(bytes, TextEncoding::UTF8, limits);
    } catch (const TextEncodingError &) {
      // Only malformed byte sequences permit a different decoding attempt.
    }
  }

  if (utf8) {
    if (controlBearingText(*utf8)) {
      if (const auto unicode = detectUnicodeTextEncoding(bytes, detection))
        throw TextEncodingError("Control-bearing UTF-8 also resembles Unicode text; choose an encoding explicitly",
                                *unicode);
    }

    return {std::move(*utf8), {TextEncoding::UTF8, TextEncodingOrigin::UTF8_VALIDATED}};
  }

  if (const auto unicode = detectUnicodeTextEncoding(bytes, detection)) {
    try {
      return detectedText(bytes, *unicode, limits);
    } catch (const TextEncodingError &) {
      if (containsNul)
        binaryText();

      throw;
    }
  }

  if (containsNul)
    binaryText();

  const auto guess = guessLegacyTextEncoding(bytes, detection);

  if (!guess.encoding || !guess.reliable)
    throw TextEncodingError("Text encoding is ambiguous; choose an encoding explicitly", guess.encoding);

  return detectedText(bytes, *guess.encoding, limits);
}

std::string decodeText(std::span<const std::uint8_t> bytes, TextEncoding encoding, const Limits &limits) {
  return decodeTextDetailed(bytes, encoding, limits).text;
}

Document loadText(std::span<const std::uint8_t> bytes, const LoadOptions &options, const Limits &limits) {
  if (options.textMode != TextMode::REFLOW && options.textMode != TextMode::LITERAL &&
      options.textMode != TextMode::AUTO) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid text mode");
  }

  auto decoded = decodeTextDetailed(bytes, options.textEncoding, limits, options.detection);
  auto &text = decoded.text;
  const auto mode = options.textMode == TextMode::AUTO ? TextMode::LITERAL : options.textMode;
  Document document;

  document.format = BookFormat::TEXT;
  document.textLayout = TextLayoutInfo{mode, options.textMode == TextMode::AUTO};
  document.textDecoding = decoded.info;

  std::string paragraph;
  std::size_t start{};

  while (start < text.size()) {
    const auto end = text.find('\n', start);
    const auto line = std::string_view(text).substr(start, end == std::string::npos ? end : end - start);

    if (mode == TextMode::LITERAL) {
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
    addBlock(document, {}, mode == TextMode::LITERAL, limits);

  return document;
}
} // namespace reader::formats
