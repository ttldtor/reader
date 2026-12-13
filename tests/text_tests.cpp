// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../src/formats/plain_text.hpp"
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace reader;
using Bytes = std::vector<std::uint8_t>;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

void rejects(const std::function<void()> &call, ErrorCode code) {
  try {
    call();
  } catch (const ReaderError &error) {
    check(error.code == code, "Wrong error code");

    return;
  }

  throw std::runtime_error("Expected ReaderError");
}

std::string decode(const Bytes &bytes, TextEncoding encoding = TextEncoding::AUTO, Limits limits = {}) {
  return formats::decodeText(bytes, encoding, limits);
}

std::string block(const Document &document, std::size_t index) {
  const auto &paragraph = std::get<Paragraph>(document.blocks.at(index));
  std::string result;

  for (const auto &span : paragraph.spans)
    result += span.text;

  return result;
}

void decoding() {
  const Bytes utf8{0xef, 0xbb, 0xbf, 0xd0, 0x90, 0xcc, 0x81, 0xf0, 0x9f, 0x98, 0x80};
  const std::string expected("\xd0\x90\xcc\x81\xf0\x9f\x98\x80");

  check(decode(utf8) == expected, "UTF-8 BOM/scalars");
  check(decode({0xff, 0xfe, 0x10, 0x04, 0x01, 0x03, 0x3d, 0xd8, 0x00, 0xde}) == expected, "UTF-16 LE");
  check(decode({0xfe, 0xff, 0x04, 0x10, 0x03, 0x01, 0xd8, 0x3d, 0xde, 0x00}) == expected, "UTF-16 BE");
  check(decode({0x10, 0x04}, TextEncoding::UTF16_LE) == "\xd0\x90", "Explicit UTF-16");
  check(decode({0xcf, 0xf0, 0xe8, 0xe2, 0xe5, 0xf2}, TextEncoding::WINDOWS_1251) ==
          "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82",
        "CP1251 Cyrillic");
  check(decode({0x80, 0xe9}, TextEncoding::WINDOWS_1252) == "\xe2\x82\xac\xc3\xa9", "CP1252 edge bytes");
}

void extendedCodecs() {
  struct Reference {
    TextEncoding encoding;
    Bytes bytes;
    std::string expected;
  };

  // Reference bytes and UTF-8 generated independently with Python standard codecs.
  const std::vector<Reference> references{
    {TextEncoding::WINDOWS_1250, {0x50, 0xf8, 0xed, 0x6c, 0x69, 0x9a}, "\x50\xc5\x99\xc3\xad\x6c\x69\xc5\xa1"},
    {TextEncoding::WINDOWS_1253,
     {0xc5, 0xeb, 0xeb, 0xe7, 0xed, 0xe9, 0xea, 0xdc},
     "\xce\x95\xce\xbb\xce\xbb\xce\xb7\xce\xbd\xce\xb9\xce\xba\xce\xac"},
    {TextEncoding::WINDOWS_1254, {0x54, 0xfc, 0x72, 0x6b, 0xe7, 0x65}, "\x54\xc3\xbc\x72\x6b\xc3\xa7\x65"},
    {TextEncoding::WINDOWS_1255, {0xf2, 0xe1, 0xf8, 0xe9, 0xfa}, "\xd7\xa2\xd7\x91\xd7\xa8\xd7\x99\xd7\xaa"},
    {TextEncoding::WINDOWS_1256,
     {0xc7, 0xe1, 0xda, 0xd1, 0xc8, 0xed, 0xc9},
     "\xd8\xa7\xd9\x84\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a\xd8\xa9"},
    {TextEncoding::WINDOWS_1257,
     {0x4c, 0x69, 0x65, 0x74, 0x75, 0x76, 0x69, 0xf8},
     "\x4c\x69\x65\x74\x75\x76\x69\xc5\xb3"},
    {TextEncoding::WINDOWS_1258, {0x56, 0x69, 0xea, 0xf2, 0x74}, "\x56\x69\xc3\xaa\xcc\xa3\x74"},
    {TextEncoding::WINDOWS_874,
     {0xc0, 0xd2, 0xc9, 0xd2, 0xe4, 0xb7, 0xc2},
     "\xe0\xb8\xa0\xe0\xb8\xb2\xe0\xb8\xa9\xe0\xb8\xb2\xe0\xb9\x84\xe0\xb8\x97\xe0\xb8\xa2"},
    {TextEncoding::ISO_8859_1, {0x63, 0x61, 0x66, 0xe9, 0x80}, "\x63\x61\x66\xc3\xa9\xc2\x80"},
    {TextEncoding::ISO_8859_2, {0x50, 0xf8, 0xed, 0x6c, 0x69, 0xb9}, "\x50\xc5\x99\xc3\xad\x6c\x69\xc5\xa1"},
    {TextEncoding::ISO_8859_3, {0xa1, 0x65, 0x6c, 0x6c, 0x6f}, "\xc4\xa6\x65\x6c\x6c\x6f"},
    {TextEncoding::ISO_8859_4,
     {0x4c, 0x69, 0x65, 0x74, 0x75, 0x76, 0x69, 0xf9},
     "\x4c\x69\x65\x74\x75\x76\x69\xc5\xb3"},
    {TextEncoding::ISO_8859_5,
     {0xbf, 0xe0, 0xd8, 0xd2, 0xd5, 0xe2},
     "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82"},
    {TextEncoding::ISO_8859_6,
     {0xc7, 0xe4, 0xd9, 0xd1, 0xc8, 0xea, 0xc9},
     "\xd8\xa7\xd9\x84\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a\xd8\xa9"},
    {TextEncoding::ISO_8859_7,
     {0xc5, 0xeb, 0xeb, 0xe7, 0xed, 0xe9, 0xea, 0xdc},
     "\xce\x95\xce\xbb\xce\xbb\xce\xb7\xce\xbd\xce\xb9\xce\xba\xce\xac"},
    {TextEncoding::ISO_8859_8, {0xf2, 0xe1, 0xf8, 0xe9, 0xfa}, "\xd7\xa2\xd7\x91\xd7\xa8\xd7\x99\xd7\xaa"},
    {TextEncoding::ISO_8859_10,
     {0xcd, 0x73, 0x6c, 0x65, 0x6e, 0x73, 0x6b, 0x61},
     "\xc3\x8d\x73\x6c\x65\x6e\x73\x6b\x61"},
    {TextEncoding::ISO_8859_13,
     {0x4c, 0x69, 0x65, 0x74, 0x75, 0x76, 0x69, 0xf8},
     "\x4c\x69\x65\x74\x75\x76\x69\xc5\xb3"},
    {TextEncoding::ISO_8859_14, {0xa1, 0x65, 0x61, 0xb3}, "\xe1\xb8\x82\x65\x61\xc4\xa1"},
    {TextEncoding::ISO_8859_15, {0x63, 0x61, 0x66, 0xe9, 0x20, 0xa4}, "\x63\x61\x66\xc3\xa9\x20\xe2\x82\xac"},
    {TextEncoding::ISO_8859_16, {0x52, 0x6f, 0x6d, 0xe2, 0x6e, 0xe3}, "\x52\x6f\x6d\xc3\xa2\x6e\xc4\x83"},
    {TextEncoding::KOI8_U,
     {0xf5, 0xcb, 0xd2, 0xc1, 0xa7, 0xce, 0xc1},
     "\xd0\xa3\xd0\xba\xd1\x80\xd0\xb0\xd1\x97\xd0\xbd\xd0\xb0"},
    {TextEncoding::MACINTOSH, {0x63, 0x61, 0x66, 0x8e}, "\x63\x61\x66\xc3\xa9"},
    {TextEncoding::X_MAC_CYRILLIC,
     {0x8f, 0xf0, 0xe8, 0xe2, 0xe5, 0xf2},
     "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82"},
    {TextEncoding::SHIFT_JIS, {0x93, 0xfa, 0x96, 0x7b, 0x8c, 0xea}, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"},
    {TextEncoding::GBK, {0xd6, 0xd0, 0xce, 0xc4}, "\xe4\xb8\xad\xe6\x96\x87"},
    {TextEncoding::GB18030,
     {0xd6, 0xd0, 0xce, 0xc4, 0x94, 0x39, 0xfc, 0x36},
     "\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x98\x80"},
    {TextEncoding::BIG5, {0xa4, 0xa4, 0xa4, 0xe5}, "\xe4\xb8\xad\xe6\x96\x87"},
    {TextEncoding::EUC_JP, {0xc6, 0xfc, 0xcb, 0xdc, 0xb8, 0xec}, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"},
    {TextEncoding::EUC_KR, {0xc7, 0xd1, 0xb1, 0xb9, 0xbe, 0xee}, "\xed\x95\x9c\xea\xb5\xad\xec\x96\xb4"},
    {TextEncoding::ISO_2022_JP,
     {0x1b, 0x24, 0x42, 0x46, 0x7c, 0x4b, 0x5c, 0x38, 0x6c, 0x1b, 0x28, 0x42},
     "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"},
  };
  for (const auto &reference : references) {
    if (decode(reference.bytes, reference.encoding) != reference.expected)
      throw std::runtime_error("Codec reference failed: " + std::string(textEncodingName(reference.encoding)));
  }
  check(decode({0x80}, TextEncoding::ISO_8859_1) == "\xc2\x80", "True Latin-1 differs from Windows-1252");
  check(decode({0x88, 0x62}, TextEncoding::BIG5) == "\xc3\x8a\xcc\x84", "Big5 emits both mapped scalars");

  Bytes big5Boundary(255, 'a');

  big5Boundary.insert(big5Boundary.end(), {0x88, 0x62});
  check(decode(big5Boundary, TextEncoding::BIG5) == std::string(255, 'a') + "\xc3\x8a\xcc\x84",
        "Big5 pending second scalar crosses the output buffer boundary");
  Bytes many;
  std::string expected;
  for (unsigned index = 0; index < 600; ++index) {
    many.insert(many.end(), {0x93, 0xfa});
    expected += "\xe6\x97\xa5";
  }
  check(decode(many, TextEncoding::SHIFT_JIS) == expected, "Multibyte decoder crosses output buffers");
  for (const auto &info : textEncodings()) {
    check(decode({}, info.encoding).empty(), "Empty input is valid for each codec");
    rejects(
      [&] {
        decode({0}, info.encoding);
      },
      ErrorCode::INVALID_DOCUMENT);
  }
}

void encodingRegistry() {
  check(static_cast<int>(TextEncoding::AUTO) == 0 && static_cast<int>(TextEncoding::KOI8_R) == 7,
        "Existing encoding enum values remain stable");
  check(textEncodings().size() == 40, "Actual codec registry size");
  for (const auto &info : textEncodings()) {
    check(parseTextEncoding(info.name) == info.encoding, "Registry name round trip");
    check(textEncodingName(info.encoding) == info.name && !info.label.empty(), "Stable encoding name and label");
    for (const auto &other : textEncodings()) {
      if (&info != &other)
        check(info.encoding != other.encoding && info.name != other.name, "Unique encoding registry");
    }
  }
  check(parseTextEncoding(" AUTO ") == TextEncoding::AUTO, "Automatic alias");
  check(parseTextEncoding("strict-auto") == TextEncoding::STRICT_AUTO, "Strict policy alias");
  check(parseTextEncoding(" WINDOWS_1251 ") == TextEncoding::WINDOWS_1251, "Case/separator normalization");
  check(parseTextEncoding("latin1") == TextEncoding::ISO_8859_1, "Latin-1 alias is not Windows-1252");
  check(parseTextEncoding("cp932") == TextEncoding::SHIFT_JIS, "Common Shift JIS alias");
  check(!parseTextEncoding("unknown") && !parseTextEncoding(std::string_view("utf8\0", 5)), "Invalid names");
}

void unicodeAndStrictPolicy() {
  const Bytes little{0xff, 0xfe, 0, 0, 0x41, 0, 0, 0, 0, 0xf6, 1, 0};
  const Bytes big{0, 0, 0xfe, 0xff, 0, 0, 0, 0x41, 0, 1, 0xf6, 0};
  check(decode(little) == "A\xf0\x9f\x98\x80", "UTF-32 LE BOM/scalar");
  check(decode(big) == "A\xf0\x9f\x98\x80", "UTF-32 BE BOM/scalar");
  check(decode({0xff, 0xfe, 0, 0}).empty(), "Longest UTF-32 BOM consumes the complete prefix");
  check(decode({0, 0, 0xfe, 0xff}).empty(), "Empty UTF-32 BE BOM document");
  check(decode({'A', 0, 0, 0}, TextEncoding::UTF32_LE) == "A", "Explicit BOMless UTF-32");
  for (const auto &bytes : {Bytes{0, 0xd8, 0, 0}, Bytes{0, 0, 0x11, 0}, Bytes{0x41, 0, 0}})
    rejects(
      [&] {
        decode(bytes, TextEncoding::UTF32_LE);
      },
      ErrorCode::INVALID_DOCUMENT);
  rejects(
    [&] {
      decode({0xff, 0xfe, 0, 0}, TextEncoding::UTF16_LE);
    },
    ErrorCode::INVALID_DOCUMENT);
  rejects(
    [&] {
      decode({0, 0, 0, 0}, TextEncoding::UTF32_BE);
    },
    ErrorCode::INVALID_DOCUMENT);
  rejects(
    [&] {
      decode({0xe9}, TextEncoding::STRICT_AUTO);
    },
    ErrorCode::INVALID_DOCUMENT);
  check(decode(little, TextEncoding::STRICT_AUTO) == "A\xf0\x9f\x98\x80", "Strict auto still honors UTF-32 BOM");
  const auto explicitResult = formats::decodeTextDetailed({little.data(), little.size()}, TextEncoding::UTF32_LE, {});
  check(explicitResult.info.encoding == TextEncoding::UTF32_LE &&
          explicitResult.info.origin == TextEncodingOrigin::EXPLICIT,
        "Explicit decoding provenance");
  const auto bomResult = formats::decodeTextDetailed(big, TextEncoding::AUTO, {});
  check(bomResult.info.encoding == TextEncoding::UTF32_BE && bomResult.info.origin == TextEncodingOrigin::BOM,
        "BOM decoding provenance");
  const auto utf8Result = formats::decodeTextDetailed(Bytes{'o', 'k'}, TextEncoding::AUTO, {});
  check(utf8Result.info.origin == TextEncodingOrigin::UTF8_VALIDATED, "Validated UTF-8 provenance");
  const auto doc = formats::loadText(Bytes{'o', 'k'}, {}, {});
  check(doc.textDecoding && doc.textDecoding->encoding == TextEncoding::UTF8, "Text document exposes decoding");
}

void invalidMultibyte() {
  struct Invalid {
    TextEncoding encoding;
    Bytes bytes;
  };

  const std::vector<Invalid> invalid{{TextEncoding::SHIFT_JIS, {0x82}},
                                     {TextEncoding::SHIFT_JIS, {0x82, 0x20}},
                                     {TextEncoding::GBK, {0x81}},
                                     {TextEncoding::GBK, {0x81, 0x20}},
                                     {TextEncoding::GB18030, {0x81, 0x30, 0x81}},
                                     {TextEncoding::GB18030, {0x81, 0x30, 0x81, 0x20}},
                                     {TextEncoding::BIG5, {0x81}},
                                     {TextEncoding::BIG5, {0x81, 0x20}},
                                     {TextEncoding::EUC_JP, {0x8f, 0xa1}},
                                     {TextEncoding::EUC_JP, {0x8f, 0x20}},
                                     {TextEncoding::EUC_KR, {0x81}},
                                     {TextEncoding::EUC_KR, {0x81, 0x20}},
                                     {TextEncoding::ISO_2022_JP, {0x1b}},
                                     {TextEncoding::ISO_2022_JP, {0x1b, 0x24}},
                                     {TextEncoding::ISO_8859_3, {0xa5}}};
  for (const auto &entry : invalid) {
    rejects(
      [&] {
        decode(entry.bytes, entry.encoding);
      },
      ErrorCode::INVALID_DOCUMENT);
  }
  Limits limit;
  limit.maxExpandedBytes = 2;
  rejects(
    [&] {
      decode({0x93, 0xfa}, TextEncoding::SHIFT_JIS, limit);
    },
    ErrorCode::LIMIT_EXCEEDED);
}

void automaticDetection() {
  const Bytes validControlUtf8{'A', '\t', 'B', '\t', 'C', '\t', 'D', '\t', 'E', '\t', 'F', '\t', 'G', '\t', 'H', 0x04};

  try {
    (void)formats::decodeTextDetailed(validControlUtf8, TextEncoding::AUTO, {});
    throw std::runtime_error("Valid control-bearing UTF-8 was silently reinterpreted");
  } catch (const TextEncodingError &error) {
    check(error.suggestion == TextEncoding::UTF16_LE, "Ambiguous UTF-8 offers the Unicode candidate for review");
  }

  check(decode(validControlUtf8, TextEncoding::STRICT_AUTO) == "A\tB\tC\tD\tE\tF\tG\tH\x04",
        "Strict automatic mode preserves valid UTF-8 controls");
  check(formats::decodeTextDetailed(Bytes{'A', '\t', 'B', '\n'}, TextEncoding::AUTO, {}).info.origin ==
          TextEncodingOrigin::UTF8_VALIDATED,
        "Ordinary whitespace UTF-8 wins before Unicode heuristics");

  const std::string russian =
    "\xd0\xad\xd1\x82\xd0\xbe\x20\xd0\xb4\xd0\xbe\xd1\x81\xd1\x82\xd0\xb0\xd1\x82\xd0\xbe\xd1\x87\xd0\xbd\xd0\xbe\x20"
    "\xd0\xb4\xd0\xbb\xd0\xb8\xd0\xbd\xd0\xbd\xd1\x8b\xd0\xb9\x20\xd1\x80\xd1\x83\xd1\x81\xd1\x81\xd0\xba\xd0\xb8\xd0"
    "\xb9\x20\xd1\x82\xd0\xb5\xd0\xba\xd1\x81\xd1\x82\x2c\x20\xd0\xba\xd0\xbe\xd1\x82\xd0\xbe\xd1\x80\xd1\x8b\xd0\xb9"
    "\x20\xd0\xbf\xd0\xbe\xd0\xb7\xd0\xb2\xd0\xbe\xd0\xbb\xd1\x8f\xd0\xb5\xd1\x82\x20\xd0\xbe\xd0\xbf\xd1\x80\xd0\xb5"
    "\xd0\xb4\xd0\xb5\xd0\xbb\xd0\xb8\xd1\x82\xd1\x8c\x20\xd0\xba\xd0\xbe\xd0\xb4\xd0\xb8\xd1\x80\xd0\xbe\xd0\xb2\xd0"
    "\xba\xd1\x83\x20\xd1\x81\xd1\x82\xd0\xb0\xd1\x80\xd0\xbe\xd0\xb9\x20\xd0\xba\xd0\xbd\xd0\xb8\xd0\xb3\xd0\xb8\x2e"
    "\x20";
  const Bytes cp1251{0xdd, 0xf2, 0xee, 0x20, 0xe4, 0xee, 0xf1, 0xf2, 0xe0, 0xf2, 0xee, 0xf7, 0xed, 0xee, 0x20, 0xe4,
                     0xeb, 0xe8, 0xed, 0xed, 0xfb, 0xe9, 0x20, 0xf0, 0xf3, 0xf1, 0xf1, 0xea, 0xe8, 0xe9, 0x20, 0xf2,
                     0xe5, 0xea, 0xf1, 0xf2, 0x2c, 0x20, 0xea, 0xee, 0xf2, 0xee, 0xf0, 0xfb, 0xe9, 0x20, 0xef, 0xee,
                     0xe7, 0xe2, 0xee, 0xeb, 0xff, 0xe5, 0xf2, 0x20, 0xee, 0xef, 0xf0, 0xe5, 0xe4, 0xe5, 0xeb, 0xe8,
                     0xf2, 0xfc, 0x20, 0xea, 0xee, 0xe4, 0xe8, 0xf0, 0xee, 0xe2, 0xea, 0xf3, 0x20, 0xf1, 0xf2, 0xe0,
                     0xf0, 0xee, 0xe9, 0x20, 0xea, 0xed, 0xe8, 0xe3, 0xe8, 0x2e, 0x20};
  Bytes legacy;
  std::string expected;

  for (unsigned index = 0; index < 32; ++index) {
    legacy.insert(legacy.end(), cp1251.begin(), cp1251.end());
    expected += russian;
  }

  const auto guessed = formats::decodeTextDetailed(legacy, TextEncoding::AUTO, {});

  check(guessed.text == expected && guessed.info.encoding == TextEncoding::WINDOWS_1251 &&
          guessed.info.origin == TextEncodingOrigin::DETECTED,
        "Reliable legacy text is detected and validated");
  rejects(
    [&] {
      decode(legacy, TextEncoding::STRICT_AUTO);
    },
    ErrorCode::INVALID_DOCUMENT);

  TextDetectionOptions insufficient;

  insufficient.minNonAsciiBytes = legacy.size() + 1;
  rejects(
    [&] {
      formats::decodeTextDetailed(legacy, TextEncoding::AUTO, {}, insufficient);
    },
    ErrorCode::INVALID_DOCUMENT);
  rejects(
    [&] {
      decode({0xcf, 0xf0, 0xe8, 0xe2, 0xe5, 0xf2});
    },
    ErrorCode::INVALID_DOCUMENT);

  const std::string ascii = "A complete paragraph in an old Unicode document.\n";

  for (const auto codec :
       {TextEncoding::UTF16_LE, TextEncoding::UTF16_BE, TextEncoding::UTF32_LE, TextEncoding::UTF32_BE}) {
    Bytes source;
    const bool little = codec == TextEncoding::UTF16_LE || codec == TextEncoding::UTF32_LE;
    const auto width = codec == TextEncoding::UTF32_LE || codec == TextEncoding::UTF32_BE ? 4u : 2u;

    for (const auto character : ascii) {
      for (unsigned lane = 0; lane < width; ++lane)
        source.push_back(lane == (little ? 0u : width - 1) ? static_cast<std::uint8_t>(character) : 0);
    }

    const auto detected = formats::decodeTextDetailed(source, TextEncoding::AUTO, {});

    check(detected.text == ascii && detected.info.encoding == codec &&
            detected.info.origin == TextEncodingOrigin::DETECTED,
          "Strong BOMless Unicode lane pattern");

    Limits decodedLimit;

    decodedLimit.maxExpandedBytes = ascii.size() - 1;
    rejects(
      [&] {
        formats::decodeTextDetailed(source, TextEncoding::AUTO, decodedLimit);
      },
      ErrorCode::LIMIT_EXCEEDED);
    rejects(
      [&] {
        decode(source, TextEncoding::STRICT_AUTO);
      },
      ErrorCode::INVALID_DOCUMENT);
  }

  TextDetectionOptions sample;

  sample.maxSampleBytes = 128;
  legacy.push_back(0x98);
  rejects(
    [&] {
      formats::decodeTextDetailed(legacy, TextEncoding::AUTO, {}, sample);
    },
    ErrorCode::INVALID_DOCUMENT);

  Bytes utf16;

  for (unsigned index = 0; index < 256; ++index)
    utf16.insert(utf16.end(), {'A', 0});

  utf16.insert(utf16.end(), {0, 0xd8});

  try {
    (void)formats::decodeTextDetailed(utf16, TextEncoding::AUTO, {}, sample);
    throw std::runtime_error("Malformed Unicode hypothesis with NUL was accepted");
  } catch (const TextEncodingError &) {
    throw std::runtime_error("Malformed Unicode hypothesis changed binary NUL into an encoding retry");
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::INVALID_DOCUMENT, "Malformed Unicode hypothesis retains ordinary binary error");
  }

  TextDetectionOptions invalid;

  invalid.maxSampleBytes = 0;
  rejects(
    [&] {
      formats::decodeTextDetailed(Bytes{'A'}, TextEncoding::AUTO, {}, invalid);
    },
    ErrorCode::INVALID_DOCUMENT);
}

void legacyTables() {
  Bytes highBytes;

  for (unsigned byte = 0x80; byte <= 0xff; ++byte)
    highBytes.push_back(static_cast<std::uint8_t>(byte));

  // Expected sequences independently generated from Python's standard codecs.
  const std::string cp866 =
    "\xd0\x90\xd0\x91\xd0\x92\xd0\x93\xd0\x94\xd0\x95\xd0\x96\xd0\x97\xd0\x98\xd0\x99\xd0\x9a\xd0\x9b"
    "\xd0\x9c\xd0\x9d\xd0\x9e\xd0\x9f\xd0\xa0\xd0\xa1\xd0\xa2\xd0\xa3\xd0\xa4\xd0\xa5\xd0\xa6\xd0\xa7"
    "\xd0\xa8\xd0\xa9\xd0\xaa\xd0\xab\xd0\xac\xd0\xad\xd0\xae\xd0\xaf\xd0\xb0\xd0\xb1\xd0\xb2\xd0\xb3"
    "\xd0\xb4\xd0\xb5\xd0\xb6\xd0\xb7\xd0\xb8\xd0\xb9\xd0\xba\xd0\xbb\xd0\xbc\xd0\xbd\xd0\xbe\xd0\xbf"
    "\xe2\x96\x91\xe2\x96\x92\xe2\x96\x93\xe2\x94\x82\xe2\x94\xa4\xe2\x95\xa1\xe2\x95\xa2\xe2\x95\x96"
    "\xe2\x95\x95\xe2\x95\xa3\xe2\x95\x91\xe2\x95\x97\xe2\x95\x9d\xe2\x95\x9c\xe2\x95\x9b\xe2\x94\x90"
    "\xe2\x94\x94\xe2\x94\xb4\xe2\x94\xac\xe2\x94\x9c\xe2\x94\x80\xe2\x94\xbc\xe2\x95\x9e\xe2\x95\x9f"
    "\xe2\x95\x9a\xe2\x95\x94\xe2\x95\xa9\xe2\x95\xa6\xe2\x95\xa0\xe2\x95\x90\xe2\x95\xac\xe2\x95\xa7"
    "\xe2\x95\xa8\xe2\x95\xa4\xe2\x95\xa5\xe2\x95\x99\xe2\x95\x98\xe2\x95\x92\xe2\x95\x93\xe2\x95\xab"
    "\xe2\x95\xaa\xe2\x94\x98\xe2\x94\x8c\xe2\x96\x88\xe2\x96\x84\xe2\x96\x8c\xe2\x96\x90\xe2\x96\x80"
    "\xd1\x80\xd1\x81\xd1\x82\xd1\x83\xd1\x84\xd1\x85\xd1\x86\xd1\x87\xd1\x88\xd1\x89\xd1\x8a\xd1\x8b"
    "\xd1\x8c\xd1\x8d\xd1\x8e\xd1\x8f\xd0\x81\xd1\x91\xd0\x84\xd1\x94\xd0\x87\xd1\x97\xd0\x8e\xd1\x9e"
    "\xc2\xb0\xe2\x88\x99\xc2\xb7\xe2\x88\x9a\xe2\x84\x96\xc2\xa4\xe2\x96\xa0\xc2\xa0";
  const std::string koi8 =
    "\xe2\x94\x80\xe2\x94\x82\xe2\x94\x8c\xe2\x94\x90\xe2\x94\x94\xe2\x94\x98\xe2\x94\x9c\xe2\x94\xa4"
    "\xe2\x94\xac\xe2\x94\xb4\xe2\x94\xbc\xe2\x96\x80\xe2\x96\x84\xe2\x96\x88\xe2\x96\x8c\xe2\x96\x90"
    "\xe2\x96\x91\xe2\x96\x92\xe2\x96\x93\xe2\x8c\xa0\xe2\x96\xa0\xe2\x88\x99\xe2\x88\x9a\xe2\x89\x88"
    "\xe2\x89\xa4\xe2\x89\xa5\xc2\xa0\xe2\x8c\xa1\xc2\xb0\xc2\xb2\xc2\xb7\xc3\xb7\xe2\x95\x90\xe2\x95"
    "\x91\xe2\x95\x92\xd1\x91\xe2\x95\x93\xe2\x95\x94\xe2\x95\x95\xe2\x95\x96\xe2\x95\x97\xe2\x95\x98"
    "\xe2\x95\x99\xe2\x95\x9a\xe2\x95\x9b\xe2\x95\x9c\xe2\x95\x9d\xe2\x95\x9e\xe2\x95\x9f\xe2\x95\xa0"
    "\xe2\x95\xa1\xd0\x81\xe2\x95\xa2\xe2\x95\xa3\xe2\x95\xa4\xe2\x95\xa5\xe2\x95\xa6\xe2\x95\xa7\xe2"
    "\x95\xa8\xe2\x95\xa9\xe2\x95\xaa\xe2\x95\xab\xe2\x95\xac\xc2\xa9\xd1\x8e\xd0\xb0\xd0\xb1\xd1\x86"
    "\xd0\xb4\xd0\xb5\xd1\x84\xd0\xb3\xd1\x85\xd0\xb8\xd0\xb9\xd0\xba\xd0\xbb\xd0\xbc\xd0\xbd\xd0\xbe"
    "\xd0\xbf\xd1\x8f\xd1\x80\xd1\x81\xd1\x82\xd1\x83\xd0\xb6\xd0\xb2\xd1\x8c\xd1\x8b\xd0\xb7\xd1\x88"
    "\xd1\x8d\xd1\x89\xd1\x87\xd1\x8a\xd0\xae\xd0\x90\xd0\x91\xd0\xa6\xd0\x94\xd0\x95\xd0\xa4\xd0\x93"
    "\xd0\xa5\xd0\x98\xd0\x99\xd0\x9a\xd0\x9b\xd0\x9c\xd0\x9d\xd0\x9e\xd0\x9f\xd0\xaf\xd0\xa0\xd0\xa1"
    "\xd0\xa2\xd0\xa3\xd0\x96\xd0\x92\xd0\xac\xd0\xab\xd0\x97\xd0\xa8\xd0\xad\xd0\xa9\xd0\xa7\xd0\xaa";

  check(decode(highBytes, TextEncoding::CP866) == cp866, "Complete CP866 upper table");
  check(decode(highBytes, TextEncoding::KOI8_R) == koi8, "Complete KOI8-R upper table");
}

void encodingErrorKinds() {
  auto encodingFailure = [](const Bytes &bytes, TextEncoding encoding) {
    try {
      decode(bytes, encoding);
    } catch (const TextEncodingError &error) {
      check(error.code == ErrorCode::INVALID_DOCUMENT, "Encoding error category");
      return;
    }
    throw std::runtime_error("Expected TextEncodingError");
  };
  auto ordinaryFailure = [](const Bytes &bytes, TextEncoding encoding) {
    try {
      decode(bytes, encoding);
    } catch (const TextEncodingError &) {
      throw std::runtime_error("Binary NUL or invalid option triggered an encoding retry");
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::INVALID_DOCUMENT, "Ordinary invalid document category");
      return;
    }
    throw std::runtime_error("Expected ordinary ReaderError");
  };

  encodingFailure({0xff}, TextEncoding::AUTO);
  encodingFailure({0xef, 0xbb, 0xbf}, TextEncoding::UTF16_LE);
  encodingFailure({0x98}, TextEncoding::WINDOWS_1251);
  encodingFailure({0xff, 0xfe, 0x41, 0x00}, TextEncoding::CP866);
  check(decode({0xff, 0xfe, 0x41, 0x00}, TextEncoding::UTF16_LE) == "A",
        "Matching UTF-16 BOM permits ordinary zero bytes");
  ordinaryFailure({0xef, 0xbb, 0xbf, 0x00}, TextEncoding::CP866);
  ordinaryFailure({0xff, 0xfe, 0x41, 0x00, 0x00, 0x00}, TextEncoding::CP866);
  ordinaryFailure({0xff, 0x00}, TextEncoding::AUTO);
  ordinaryFailure({0xff, 0xfe, 0x41, 0x00, 0x00, 0x00}, TextEncoding::AUTO);
  ordinaryFailure({0}, TextEncoding::CP866);
  ordinaryFailure({'x'}, static_cast<TextEncoding>(-1));
}

void selectedFormatControlsRetry() {
  auto root = std::filesystem::temp_directory_path();
  std::random_device random;
  std::filesystem::path folder;

  for (unsigned attempt = 0; attempt < 20; ++attempt) {
    folder = root / ("reader-text-encoding-" + std::to_string(random()));
    if (std::filesystem::create_directory(folder))
      break;
    folder.clear();
  }
  check(!folder.empty(), "Could not create private encoding fixture directory");
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
  } cleanup{folder};

  const auto disguised = folder / "container.txt";
  {
    std::ofstream out(disguised, std::ios::binary);
    out << "{\\rtf1\\ansi\\ansicpg1252 \\'81}";
    check(static_cast<bool>(out), "Could not write RTF fixture");
  }
  try {
    (void)loadBook(disguised);
    throw std::runtime_error("Expected a decoding failure in RTF fixture");
  } catch (const TextEncodingError &) {
    throw std::runtime_error("RTF detected by content must not offer standalone text retry");
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::INVALID_DOCUMENT, "Container decoder error category");
  }

  const auto text = folder / "standalone.txt";
  {
    std::ofstream out(text, std::ios::binary);
    out.put(static_cast<char>(0xff));
    check(static_cast<bool>(out), "Could not write text fixture");
  }
  try {
    (void)loadBook(text);
    throw std::runtime_error("Expected standalone decoding failure");
  } catch (const TextEncodingError &error) {
    check(error.code == ErrorCode::INVALID_DOCUMENT, "Standalone encoding retry category");
  }

  LoadOptions explicitOptions;

  explicitOptions.textEncoding = TextEncoding::WINDOWS_1252;

  for (const auto *name : {"standalone.md", "standalone.html"}) {
    const auto path = folder / name;

    {
      std::ofstream out(path, std::ios::binary);

      out << "<p>caf\xe9</p>";
      check(static_cast<bool>(out), "Could not write standalone metadata fixture");
    }

    const auto document = loadBook(path, {}, explicitOptions);

    check(document.textDecoding && document.textDecoding->encoding == TextEncoding::WINDOWS_1252 &&
            document.textDecoding->origin == TextEncodingOrigin::EXPLICIT,
          "Markdown/HTML preserve the effective standalone codec");
  }

  const auto xhtml = folder / "standalone.xhtml";

  {
    std::ofstream out(xhtml, std::ios::binary);

    out << "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\"><body><p>XML</p></body></html>";
    check(static_cast<bool>(out), "Could not write XHTML metadata fixture");
  }

  check(!loadBook(xhtml, {}, explicitOptions).textDecoding, "XHTML keeps XML encoding rules and no standalone metadata");
}

void errors() {
  const auto invalidEncoding = static_cast<TextEncoding>(-1);
  const auto invalidMode = static_cast<TextMode>(-1);

  for (const Bytes bytes : {Bytes{}, Bytes{'x'}, Bytes{0xef, 0xbb, 0xbf}}) {
    rejects(
      [&] {
        decode(bytes, invalidEncoding);
      },
      ErrorCode::INVALID_DOCUMENT);

    LoadOptions options;

    options.textMode = invalidMode;

    rejects(
      [&] {
        formats::loadText(bytes, options, {});
      },
      ErrorCode::INVALID_DOCUMENT);
  }

  for (const Bytes bytes : {Bytes{0xc0, 0x80}, Bytes{0xe0, 0x80, 0x80}, Bytes{0xed, 0xa0, 0x80},
                            Bytes{0xf4, 0x90, 0x80, 0x80}, Bytes{0xf0, 0x9f}, Bytes{0x80}, Bytes{0}}) {
    rejects(
      [&] {
        decode(bytes);
      },
      ErrorCode::INVALID_DOCUMENT);
  }
  for (const Bytes bytes : {Bytes{0xff, 0xfe, 0x00}, Bytes{0xff, 0xfe, 0x00, 0xdc}, Bytes{0xff, 0xfe, 0x00, 0xd8},
                            Bytes{0xff, 0xfe, 0x00, 0xd8, 0x41, 0x00}}) {
    rejects(
      [&] {
        decode(bytes);
      },
      ErrorCode::INVALID_DOCUMENT);
  }
  rejects(
    [] {
      decode({0xef, 0xbb, 0xbf}, TextEncoding::UTF16_LE);
    },
    ErrorCode::INVALID_DOCUMENT);
  rejects(
    [] {
      decode({0x98}, TextEncoding::WINDOWS_1251);
    },
    ErrorCode::INVALID_DOCUMENT);
  for (auto byte : {0x81, 0x8d, 0x8f, 0x90, 0x9d})
    rejects(
      [&] {
        decode({static_cast<std::uint8_t>(byte)}, TextEncoding::WINDOWS_1252);
      },
      ErrorCode::INVALID_DOCUMENT);
}

void paragraphs() {
  const Bytes input{' ', 'a', ' ', '\r', '\n', 'b', '\r', '\t', '\n', 'c', '\n'};
  LoadOptions reflowOptions;

  reflowOptions.textMode = TextMode::REFLOW;

  auto reflow = formats::loadText(input, reflowOptions, {});

  check(reflow.blocks.size() == 2 && block(reflow, 0) == "a b" && block(reflow, 1) == "c", "Reflow");
  LoadOptions options;

  options.textMode = TextMode::LITERAL;

  auto literal = formats::loadText(input, options, {});

  check(literal.blocks.size() == 4 && block(literal, 0) == " a " && block(literal, 2) == "\t", "Literal");
  for (const auto &entry : literal.blocks)
    check(std::get<Paragraph>(entry).preformatted, "Literal PRE");

  auto ending = formats::loadText(Bytes{'a', '\n', '\n'}, options, {});

  check(ending.blocks.size() == 2 && block(ending, 1).empty(), "No phantom final line");
  check(formats::loadText({}, options, {}).blocks.size() == 1, "Empty literal");
  check(formats::loadText(Bytes{' ', '\n'}, {}, {}).blocks.size() == 1, "Blank reflow");
  check(decode({'a', '\r', '\n', 'b', '\r', 'c'}) == "a\nb\nc", "Newlines");
  check(decode({0x1b, 0x0c}) == std::string("\x1b\x0c", 2), "Controls retained");
}

void automaticLayout() {
  const std::string source =
    "  Author\r\n"
    "     Title\r\n"
    "\r\n"
    "     First  paragraph starts with an indent and  repeated spaces.\r\n"
    "A soft source wrap follows this first line.\r\n"
    "     Second paragraph starts with five spaces.\r\n"
    "\tA tabbed continuation.\r\n"
    "     Uniform margin remains.\r\n"
    "     Another uniform margin.\r\n"
    "  A verse line,\r\n"
    "       A shorter line!\r\n"
    "\xd0\x9b\xd1\x83\xd0\xbd\xd0\xb0,\r\n";
  const Bytes input(source.begin(), source.end());
  const std::vector<std::string> lines{
    "  Author", "     Title", "", "     First  paragraph starts with an indent and  repeated spaces.",
    "A soft source wrap follows this first line.", "     Second paragraph starts with five spaces.",
    "\tA tabbed continuation.", "     Uniform margin remains.", "     Another uniform margin.",
    "  A verse line,", "       A shorter line!", "\xd0\x9b\xd1\x83\xd0\xbd\xd0\xb0,"};
  const auto automatic = formats::loadText(input, {}, {});

  check(automatic.textLayout && automatic.textLayout->mode == TextMode::LITERAL && automatic.textLayout->automatic,
        "AUTO resolves to source-preserving layout");
  check(automatic.blocks.size() == lines.size(), "AUTO preserves blank lines and final terminator");

  LoadOptions options;

  options.textMode = TextMode::LITERAL;

  const auto literal = formats::loadText(input, options, {});

  check(literal.textLayout && literal.textLayout->mode == TextMode::LITERAL && !literal.textLayout->automatic &&
          literal.blocks.size() == lines.size(),
        "Explicit literal retains its provenance and line count");
  for (std::size_t index = 0; index < lines.size(); ++index) {
    check(block(automatic, index) == lines[index] && block(literal, index) == lines[index],
          "AUTO and literal preserve each decoded source line");
    check(std::get<Paragraph>(automatic.blocks[index]).preformatted &&
            std::get<Paragraph>(literal.blocks[index]).preformatted,
          "Preserved source lines use preformatted layout");
  }

  options.textMode = TextMode::REFLOW;

  const auto reflow = formats::loadText(input, options, {});

  check(reflow.textLayout && reflow.textLayout->mode == TextMode::REFLOW && !reflow.textLayout->automatic &&
          reflow.blocks.size() == 2 && block(reflow, 0) == "Author Title" &&
          block(reflow, 1).starts_with("First  paragraph starts with an indent and  repeated spaces. A soft source wrap"),
        "Explicit reflow still joins adjacent nonblank lines");
  const auto ending = formats::loadText(Bytes{'a', '\n', '\n'}, {}, {});

  check(ending.blocks.size() == 2 && block(ending, 1).empty(), "Final terminator creates no phantom line");
  const auto empty = formats::loadText({}, {}, {});

  check(empty.blocks.size() == 1 && block(empty, 0).empty(), "Empty AUTO document remains readable");
  const Bytes longLine(1024, 'x');
  const auto preserved = formats::loadText(longLine, {}, {});

  check(preserved.blocks.size() == 1 && block(preserved, 0) == std::string(1024, 'x'),
        "Long source line remains intact for viewport wrapping");
  Limits limited;

  limited.maxTextParagraphBytes = 1023;
  rejects(
    [&] {
      formats::loadText(longLine, {}, limited);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limited = {};
  limited.maxBlocks = lines.size() - 1;
  rejects(
    [&] {
      formats::loadText(input, {}, limited);
    },
    ErrorCode::LIMIT_EXCEEDED);
}

void limits() {
  Limits limits;

  limits.maxFileBytes = 1;
  rejects(
    [&] {
      decode({'a', 'b'}, TextEncoding::AUTO, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxExpandedBytes = 2;
  check(decode({0xe9}, TextEncoding::WINDOWS_1252, limits) == "\xc3\xa9", "Exact decoded limit");
  limits.maxExpandedBytes = 1;
  rejects(
    [&] {
      decode({0xe9}, TextEncoding::WINDOWS_1252, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxTextParagraphBytes = 3;
  LoadOptions reflowOptions;

  reflowOptions.textMode = TextMode::REFLOW;
  check(block(formats::loadText(Bytes{'a', '\n', 'b'}, reflowOptions, limits), 0) == "a b", "Exact paragraph limit");
  limits.maxTextParagraphBytes = 2;
  rejects(
    [&] {
      formats::loadText(Bytes{'a', '\n', 'b'}, reflowOptions, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxTextParagraphBytes = 0;
  check(formats::loadText({}, {}, limits).blocks.size() == 1, "Zero paragraph limit");
  rejects(
    [&] {
      formats::loadText(Bytes{'x'}, {}, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxBlocks = 1;
  LoadOptions literal;

  literal.textMode = TextMode::LITERAL;
  rejects(
    [&] {
      formats::loadText(Bytes{'a', '\n', '\n'}, literal, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  Bytes longLine(limits.maxTextParagraphBytes, 'x');
  auto owned = formats::loadText(longLine, {}, limits);

  longLine.clear();

  check(block(owned, 0).size() == limits.maxTextParagraphBytes, "Exact default paragraph bound and ownership");
  longLine.assign(limits.maxTextParagraphBytes + 1, 'x');
  rejects(
    [&] {
      formats::loadText(longLine, {}, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxBlocks = 0;
  rejects(
    [&] {
      formats::loadText({}, {}, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
}
} // namespace

int main() {
  try {
    decoding();
    encodingRegistry();
    extendedCodecs();
    unicodeAndStrictPolicy();
    invalidMultibyte();
    automaticDetection();
    legacyTables();
    encodingErrorKinds();
    selectedFormatControlsRetry();
    errors();
    paragraphs();
    automaticLayout();
    limits();
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
