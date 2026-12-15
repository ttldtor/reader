// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../src/formats/plain_text.hpp"
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>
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
  // WHATWG Big5 includes HKSCS extension mappings, not exact historical CP950 identity.
  check(decode({0x88, 0x62}, TextEncoding::BIG5) == "\xc3\x8a\xcc\x84", "Big5 emits both mapped scalars");
  check(decode({0x87, 0x45}, TextEncoding::BIG5) == "\xf0\xa7\x89\xa7",
        "WHATWG Big5 includes HKSCS extension mapping U+27267");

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
  check(parseTextEncoding("iso-8859-9") == TextEncoding::WINDOWS_1254, "Detector MIME alias for Windows-1254");
  check(parseTextEncoding("iso-8859-11") == TextEncoding::WINDOWS_874, "Detector MIME alias for Windows-874");
  // Lexbor's WHATWG Big5 includes HKSCS extensions, not exact historical CP950 identity.
  check(parseTextEncoding("big5-cp950") == TextEncoding::BIG5, "Detector MIME alias for Big5 CP950");
  check(parseTextEncoding("big5-hkscs") == TextEncoding::BIG5, "Detector MIME alias for Big5 HKSCS");
  // CED documents CHINESE_EUC_CN's "EUC-CN" MIME name as misnamed EUC-TW;
  // keep it unmapped rather than decoding Traditional CNS bytes as GBK.
  check(!parseTextEncoding("euc-cn") && !parseTextEncoding("EUC-CN"),
        "Unsupported detector EUC-CN MIME name is rejected");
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

void automaticLegacyReferences() {
  struct Reference {
    const char *name;
    TextEncoding encoding;
    Bytes bytes;
    std::string expected;
    std::size_t repeats;
    bool expectAmbiguous{};
  };

  // Original sentences encoded with independent Python standard codec references.
  // Each block is repeated to provide finite statistical evidence for AUTO.
  const std::vector<Reference> references{
    {"cp866 Russian",
     TextEncoding::CP866,
     {0x9d, 0xe2, 0xae, 0x20, 0xa4, 0xae, 0xe1, 0xe2, 0xa0, 0xe2, 0xae, 0xe7, 0xad, 0xae, 0x20, 0xa4, 0xab, 0xa8, 0xad,
      0xad, 0xeb, 0xa9, 0x20, 0xe0, 0xe3, 0xe1, 0xe1, 0xaa, 0xa8, 0xa9, 0x20, 0xe2, 0xa5, 0xaa, 0xe1, 0xe2, 0x2c, 0x20,
      0xaa, 0xae, 0xe2, 0xae, 0xe0, 0xeb, 0xa9, 0x20, 0xaf, 0xae, 0xa7, 0xa2, 0xae, 0xab, 0xef, 0xa5, 0xe2, 0x20, 0xaf,
      0xe0, 0xae, 0xa2, 0xa5, 0xe0, 0xa8, 0xe2, 0xec, 0x20, 0xa4, 0xa5, 0xaa, 0xae, 0xa4, 0xa8, 0xe0, 0xae, 0xa2, 0xa0,
      0xad, 0xa8, 0xa5, 0x20, 0xe1, 0xe2, 0xa0, 0xe0, 0xae, 0xa9, 0x20, 0xaa, 0xae, 0xa4, 0xa8, 0xe0, 0xae, 0xa2, 0xaa,
      0xa8, 0x20, 0xa1, 0xa5, 0xa7, 0x20, 0xae, 0xe8, 0xa8, 0xa1, 0xae, 0xaa, 0x2e, 0x20},
     "\xd0\xad\xd1\x82\xd0\xbe\x20\xd0\xb4\xd0\xbe\xd1\x81\xd1\x82\xd0\xb0\xd1"
     "\x82\xd0\xbe\xd1\x87\xd0\xbd\xd0\xbe\x20\xd0\xb4\xd0\xbb\xd0\xb8\xd0\xbd"
     "\xd0\xbd\xd1\x8b\xd0\xb9\x20\xd1\x80\xd1\x83\xd1\x81\xd1\x81\xd0\xba\xd0"
     "\xb8\xd0\xb9\x20\xd1\x82\xd0\xb5\xd0\xba\xd1\x81\xd1\x82\x2c\x20\xd0\xba"
     "\xd0\xbe\xd1\x82\xd0\xbe\xd1\x80\xd1\x8b\xd0\xb9\x20\xd0\xbf\xd0\xbe\xd0"
     "\xb7\xd0\xb2\xd0\xbe\xd0\xbb\xd1\x8f\xd0\xb5\xd1\x82\x20\xd0\xbf\xd1\x80"
     "\xd0\xbe\xd0\xb2\xd0\xb5\xd1\x80\xd0\xb8\xd1\x82\xd1\x8c\x20\xd0\xb4\xd0"
     "\xb5\xd0\xba\xd0\xbe\xd0\xb4\xd0\xb8\xd1\x80\xd0\xbe\xd0\xb2\xd0\xb0\xd0"
     "\xbd\xd0\xb8\xd0\xb5\x20\xd1\x81\xd1\x82\xd0\xb0\xd1\x80\xd0\xbe\xd0\xb9"
     "\x20\xd0\xba\xd0\xbe\xd0\xb4\xd0\xb8\xd1\x80\xd0\xbe\xd0\xb2\xd0\xba\xd0"
     "\xb8\x20\xd0\xb1\xd0\xb5\xd0\xb7\x20\xd0\xbe\xd1\x88\xd0\xb8\xd0\xb1\xd0"
     "\xbe\xd0\xba\x2e\x20",
     38},
    {"koi8-r Russian",
     TextEncoding::KOI8_R,
     {0xfc, 0xd4, 0xcf, 0x20, 0xc4, 0xcf, 0xd3, 0xd4, 0xc1, 0xd4, 0xcf, 0xde, 0xce, 0xcf, 0x20, 0xc4, 0xcc, 0xc9, 0xce,
      0xce, 0xd9, 0xca, 0x20, 0xd2, 0xd5, 0xd3, 0xd3, 0xcb, 0xc9, 0xca, 0x20, 0xd4, 0xc5, 0xcb, 0xd3, 0xd4, 0x2c, 0x20,
      0xcb, 0xcf, 0xd4, 0xcf, 0xd2, 0xd9, 0xca, 0x20, 0xd0, 0xcf, 0xda, 0xd7, 0xcf, 0xcc, 0xd1, 0xc5, 0xd4, 0x20, 0xd0,
      0xd2, 0xcf, 0xd7, 0xc5, 0xd2, 0xc9, 0xd4, 0xd8, 0x20, 0xc4, 0xc5, 0xcb, 0xcf, 0xc4, 0xc9, 0xd2, 0xcf, 0xd7, 0xc1,
      0xce, 0xc9, 0xc5, 0x20, 0xd3, 0xd4, 0xc1, 0xd2, 0xcf, 0xca, 0x20, 0xcb, 0xcf, 0xc4, 0xc9, 0xd2, 0xcf, 0xd7, 0xcb,
      0xc9, 0x20, 0xc2, 0xc5, 0xda, 0x20, 0xcf, 0xdb, 0xc9, 0xc2, 0xcf, 0xcb, 0x2e, 0x20},
     "\xd0\xad\xd1\x82\xd0\xbe\x20\xd0\xb4\xd0\xbe\xd1\x81\xd1\x82\xd0\xb0\xd1"
     "\x82\xd0\xbe\xd1\x87\xd0\xbd\xd0\xbe\x20\xd0\xb4\xd0\xbb\xd0\xb8\xd0\xbd"
     "\xd0\xbd\xd1\x8b\xd0\xb9\x20\xd1\x80\xd1\x83\xd1\x81\xd1\x81\xd0\xba\xd0"
     "\xb8\xd0\xb9\x20\xd1\x82\xd0\xb5\xd0\xba\xd1\x81\xd1\x82\x2c\x20\xd0\xba"
     "\xd0\xbe\xd1\x82\xd0\xbe\xd1\x80\xd1\x8b\xd0\xb9\x20\xd0\xbf\xd0\xbe\xd0"
     "\xb7\xd0\xb2\xd0\xbe\xd0\xbb\xd1\x8f\xd0\xb5\xd1\x82\x20\xd0\xbf\xd1\x80"
     "\xd0\xbe\xd0\xb2\xd0\xb5\xd1\x80\xd0\xb8\xd1\x82\xd1\x8c\x20\xd0\xb4\xd0"
     "\xb5\xd0\xba\xd0\xbe\xd0\xb4\xd0\xb8\xd1\x80\xd0\xbe\xd0\xb2\xd0\xb0\xd0"
     "\xbd\xd0\xb8\xd0\xb5\x20\xd1\x81\xd1\x82\xd0\xb0\xd1\x80\xd0\xbe\xd0\xb9"
     "\x20\xd0\xba\xd0\xbe\xd0\xb4\xd0\xb8\xd1\x80\xd0\xbe\xd0\xb2\xd0\xba\xd0"
     "\xb8\x20\xd0\xb1\xd0\xb5\xd0\xb7\x20\xd0\xbe\xd1\x88\xd0\xb8\xd0\xb1\xd0"
     "\xbe\xd0\xba\x2e\x20",
     38,
     true},
    {"windows-1252 Western",
     TextEncoding::WINDOWS_1252,
     {0x4c, 0x27, 0x9c, 0x75, 0x76, 0x72, 0x65, 0x20, 0x63, 0x6f, 0xfb, 0x74, 0x65, 0x20, 0x32, 0x30, 0x20, 0x80, 0x20,
      0x65, 0x74, 0x20, 0x6c, 0x65, 0x20, 0x63, 0x61, 0x66, 0xe9, 0x20, 0x63, 0x72, 0xe8, 0x6d, 0x65, 0x20, 0x65, 0x73,
      0x74, 0x20, 0x64, 0xe9, 0x6a, 0xe0, 0x20, 0x70, 0x72, 0xe9, 0x70, 0x61, 0x72, 0xe9, 0x2c, 0x20, 0x74, 0x61, 0x6e,
      0x64, 0x69, 0x73, 0x20, 0x71, 0x75, 0x65, 0x20, 0x6c, 0x27, 0xe9, 0x71, 0x75, 0x69, 0x70, 0x65, 0x20, 0x70, 0x72,
      0xe9, 0x70, 0x61, 0x72, 0x65, 0x20, 0x6c, 0x61, 0x20, 0x73, 0x6f, 0x69, 0x72, 0xe9, 0x65, 0x2e, 0x20},
     "\x4c\x27\xc5\x93\x75\x76\x72\x65\x20\x63\x6f\xc3\xbb\x74\x65\x20\x32\x30"
     "\x20\xe2\x82\xac\x20\x65\x74\x20\x6c\x65\x20\x63\x61\x66\xc3\xa9\x20\x63"
     "\x72\xc3\xa8\x6d\x65\x20\x65\x73\x74\x20\x64\xc3\xa9\x6a\xc3\xa0\x20\x70"
     "\x72\xc3\xa9\x70\x61\x72\xc3\xa9\x2c\x20\x74\x61\x6e\x64\x69\x73\x20\x71"
     "\x75\x65\x20\x6c\x27\xc3\xa9\x71\x75\x69\x70\x65\x20\x70\x72\xc3\xa9\x70"
     "\x61\x72\x65\x20\x6c\x61\x20\x73\x6f\x69\x72\xc3\xa9\x65\x2e\x20",
     45},
    {"windows-1250 Central European",
     TextEncoding::WINDOWS_1250,
     {0x5a, 0x61, 0xbf, 0xf3, 0xb3, 0xe6, 0x20, 0x67, 0xea, 0x9c, 0x6c, 0xb9, 0x20, 0x6a, 0x61, 0x9f, 0xf1, 0x2c, 0x20,
      0x61, 0x20, 0x70, 0x6f, 0x74, 0x65, 0x6d, 0x20, 0x70, 0x72, 0x7a, 0x65, 0x63, 0x7a, 0x79, 0x74, 0x61, 0x6a, 0x20,
      0x6b, 0x69, 0x6c, 0x6b, 0x61, 0x20, 0x7a, 0x64, 0x61, 0xf1, 0x20, 0x6f, 0x20, 0x70, 0x6f, 0x6c, 0x73, 0x6b, 0x69,
      0x6d, 0x20, 0x74, 0x65, 0x6b, 0x9c, 0x63, 0x69, 0x65, 0x20, 0x69, 0x20, 0x6a, 0x65, 0x67, 0x6f, 0x20, 0x6b, 0x6f,
      0x64, 0x6f, 0x77, 0x61, 0x6e, 0x69, 0x75, 0x20, 0x7a, 0x6e, 0x61, 0x6b, 0xf3, 0x77, 0x2e, 0x20},
     "\x5a\x61\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87\x20\x67\xc4\x99\xc5\x9b\x6c\xc4"
     "\x85\x20\x6a\x61\xc5\xba\xc5\x84\x2c\x20\x61\x20\x70\x6f\x74\x65\x6d\x20"
     "\x70\x72\x7a\x65\x63\x7a\x79\x74\x61\x6a\x20\x6b\x69\x6c\x6b\x61\x20\x7a"
     "\x64\x61\xc5\x84\x20\x6f\x20\x70\x6f\x6c\x73\x6b\x69\x6d\x20\x74\x65\x6b"
     "\xc5\x9b\x63\x69\x65\x20\x69\x20\x6a\x65\x67\x6f\x20\x6b\x6f\x64\x6f\x77"
     "\x61\x6e\x69\x75\x20\x7a\x6e\x61\x6b\xc3\xb3\x77\x2e\x20",
     45},
    {"windows-874 Thai",
     TextEncoding::WINDOWS_874,
     {0xb9, 0xd5, 0xe8, 0xa4, 0xd7, 0xcd, 0xa2, 0xe9, 0xcd, 0xa4, 0xc7, 0xd2, 0xc1, 0xc0, 0xd2, 0xc9, 0xd2, 0xe4,
      0xb7, 0xc2, 0xb5, 0xd1, 0xc7, 0xcd, 0xc2, 0xe8, 0xd2, 0xa7, 0xca, 0xd3, 0xcb, 0xc3, 0xd1, 0xba, 0xb7, 0xb4,
      0xca, 0xcd, 0xba, 0xa1, 0xd2, 0xc3, 0xb5, 0xc3, 0xc7, 0xa8, 0xa8, 0xd1, 0xba, 0xc3, 0xcb, 0xd1, 0xca, 0xcd,
      0xd1, 0xa1, 0xa2, 0xc3, 0xd0, 0xe1, 0xc5, 0xd0, 0xb5, 0xc3, 0xc7, 0xa8, 0xca, 0xcd, 0xba, 0xbc, 0xc5, 0xc5,
      0xd1, 0xbe, 0xb8, 0xec, 0xa1, 0xd2, 0xc3, 0xb6, 0xcd, 0xb4, 0xc3, 0xcb, 0xd1, 0xca, 0x20},
     "\xe0\xb8\x99\xe0\xb8\xb5\xe0\xb9\x88\xe0\xb8\x84\xe0\xb8\xb7\xe0\xb8\xad"
     "\xe0\xb8\x82\xe0\xb9\x89\xe0\xb8\xad\xe0\xb8\x84\xe0\xb8\xa7\xe0\xb8\xb2"
     "\xe0\xb8\xa1\xe0\xb8\xa0\xe0\xb8\xb2\xe0\xb8\xa9\xe0\xb8\xb2\xe0\xb9\x84"
     "\xe0\xb8\x97\xe0\xb8\xa2\xe0\xb8\x95\xe0\xb8\xb1\xe0\xb8\xa7\xe0\xb8\xad"
     "\xe0\xb8\xa2\xe0\xb9\x88\xe0\xb8\xb2\xe0\xb8\x87\xe0\xb8\xaa\xe0\xb8\xb3"
     "\xe0\xb8\xab\xe0\xb8\xa3\xe0\xb8\xb1\xe0\xb8\x9a\xe0\xb8\x97\xe0\xb8\x94"
     "\xe0\xb8\xaa\xe0\xb8\xad\xe0\xb8\x9a\xe0\xb8\x81\xe0\xb8\xb2\xe0\xb8\xa3"
     "\xe0\xb8\x95\xe0\xb8\xa3\xe0\xb8\xa7\xe0\xb8\x88\xe0\xb8\x88\xe0\xb8\xb1"
     "\xe0\xb8\x9a\xe0\xb8\xa3\xe0\xb8\xab\xe0\xb8\xb1\xe0\xb8\xaa\xe0\xb8\xad"
     "\xe0\xb8\xb1\xe0\xb8\x81\xe0\xb8\x82\xe0\xb8\xa3\xe0\xb8\xb0\xe0\xb9\x81"
     "\xe0\xb8\xa5\xe0\xb8\xb0\xe0\xb8\x95\xe0\xb8\xa3\xe0\xb8\xa7\xe0\xb8\x88"
     "\xe0\xb8\xaa\xe0\xb8\xad\xe0\xb8\x9a\xe0\xb8\x9c\xe0\xb8\xa5\xe0\xb8\xa5"
     "\xe0\xb8\xb1\xe0\xb8\x9e\xe0\xb8\x98\xe0\xb9\x8c\xe0\xb8\x81\xe0\xb8\xb2"
     "\xe0\xb8\xa3\xe0\xb8\x96\xe0\xb8\xad\xe0\xb8\x94\xe0\xb8\xa3\xe0\xb8\xab"
     "\xe0\xb8\xb1\xe0\xb8\xaa\x20",
     48},
    {"windows-1254 Turkish",
     TextEncoding::WINDOWS_1254,
     {0x54, 0xfc, 0x72, 0x6b, 0xe7, 0x65, 0x20, 0x6d, 0x65, 0x74, 0x69, 0x6e, 0x6c, 0x65, 0x72, 0x69, 0x20, 0x64,
      0x6f, 0xf0, 0x72, 0x75, 0x20, 0xe7, 0xf6, 0x7a, 0x6d, 0x65, 0x6b, 0x20, 0x69, 0xe7, 0x69, 0x6e, 0x20, 0xfe,
      0x2c, 0x20, 0xf0, 0x2c, 0x20, 0xfd, 0x2c, 0x20, 0xdd, 0x2c, 0x20, 0xf6, 0x2c, 0x20, 0xfc, 0x20, 0x76, 0x65,
      0x20, 0xe7, 0x20, 0x68, 0x61, 0x72, 0x66, 0x6c, 0x65, 0x72, 0x69, 0x6e, 0x69, 0x20, 0x69, 0xe7, 0x65, 0x72,
      0x65, 0x6e, 0x20, 0x75, 0x7a, 0x75, 0x6e, 0x20, 0x62, 0x69, 0x72, 0x20, 0xf6, 0x72, 0x6e, 0x65, 0x6b, 0x20,
      0x63, 0xfc, 0x6d, 0x6c, 0x65, 0x20, 0x68, 0x61, 0x7a, 0xfd, 0x72, 0x6c, 0x61, 0x64, 0xfd, 0x6b, 0x2e, 0x20},
     "\x54\xc3\xbc\x72\x6b\xc3\xa7\x65\x20\x6d\x65\x74\x69\x6e\x6c\x65\x72\x69"
     "\x20\x64\x6f\xc4\x9f\x72\x75\x20\xc3\xa7\xc3\xb6\x7a\x6d\x65\x6b\x20\x69"
     "\xc3\xa7\x69\x6e\x20\xc5\x9f\x2c\x20\xc4\x9f\x2c\x20\xc4\xb1\x2c\x20\xc4"
     "\xb0\x2c\x20\xc3\xb6\x2c\x20\xc3\xbc\x20\x76\x65\x20\xc3\xa7\x20\x68\x61"
     "\x72\x66\x6c\x65\x72\x69\x6e\x69\x20\x69\xc3\xa7\x65\x72\x65\x6e\x20\x75"
     "\x7a\x75\x6e\x20\x62\x69\x72\x20\xc3\xb6\x72\x6e\x65\x6b\x20\x63\xc3\xbc"
     "\x6d\x6c\x65\x20\x68\x61\x7a\xc4\xb1\x72\x6c\x61\x64\xc4\xb1\x6b\x2e\x20",
     38,
     true},
    {"shift-jis Japanese",
     TextEncoding::SHIFT_JIS,
     {0x93, 0xfa, 0x96, 0x7b, 0x8c, 0xea, 0x82, 0xcc, 0x95, 0xb6, 0x8f, 0xcd, 0x82, 0xf0, 0x90, 0xb3, 0x82, 0xb5, 0x82,
      0xad, 0x8c, 0x9f, 0x8f, 0x6f, 0x82, 0xb7, 0x82, 0xe9, 0x82, 0xbd, 0x82, 0xdf, 0x82, 0xc9, 0x81, 0x41, 0x82, 0xa2,
      0x82, 0xad, 0x82, 0xc2, 0x82, 0xa9, 0x82, 0xcc, 0x88, 0xea, 0x94, 0xca, 0x93, 0x49, 0x82, 0xc8, 0x8a, 0xbf, 0x8e,
      0x9a, 0x82, 0xc6, 0x89, 0xbc, 0x96, 0xbc, 0x82, 0xf0, 0x8a, 0xdc, 0x82, 0xde, 0x92, 0xb7, 0x82, 0xa2, 0x97, 0xe1,
      0x95, 0xb6, 0x82, 0xf0, 0x97, 0x70, 0x88, 0xd3, 0x82, 0xb5, 0x82, 0xdc, 0x82, 0xb5, 0x82, 0xbd, 0x81, 0x42, 0x20},
     "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe6\x96\x87\xe7\xab\xa0"
     "\xe3\x82\x92\xe6\xad\xa3\xe3\x81\x97\xe3\x81\x8f\xe6\xa4\x9c\xe5\x87\xba"
     "\xe3\x81\x99\xe3\x82\x8b\xe3\x81\x9f\xe3\x82\x81\xe3\x81\xab\xe3\x80\x81"
     "\xe3\x81\x84\xe3\x81\x8f\xe3\x81\xa4\xe3\x81\x8b\xe3\x81\xae\xe4\xb8\x80"
     "\xe8\x88\xac\xe7\x9a\x84\xe3\x81\xaa\xe6\xbc\xa2\xe5\xad\x97\xe3\x81\xa8"
     "\xe4\xbb\xae\xe5\x90\x8d\xe3\x82\x92\xe5\x90\xab\xe3\x82\x80\xe9\x95\xb7"
     "\xe3\x81\x84\xe4\xbe\x8b\xe6\x96\x87\xe3\x82\x92\xe7\x94\xa8\xe6\x84\x8f"
     "\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f\xe3\x80\x82\x20",
     44},
    {"euc-jp Japanese",
     TextEncoding::EUC_JP,
     {0xc6, 0xfc, 0xcb, 0xdc, 0xb8, 0xec, 0xa4, 0xce, 0xca, 0xb8, 0xbe, 0xcf, 0xa4, 0xf2, 0xc0, 0xb5, 0xa4, 0xb7, 0xa4,
      0xaf, 0xb8, 0xa1, 0xbd, 0xd0, 0xa4, 0xb9, 0xa4, 0xeb, 0xa4, 0xbf, 0xa4, 0xe1, 0xa4, 0xcb, 0xa1, 0xa2, 0xa4, 0xa4,
      0xa4, 0xaf, 0xa4, 0xc4, 0xa4, 0xab, 0xa4, 0xce, 0xb0, 0xec, 0xc8, 0xcc, 0xc5, 0xaa, 0xa4, 0xca, 0xb4, 0xc1, 0xbb,
      0xfa, 0xa4, 0xc8, 0xb2, 0xbe, 0xcc, 0xbe, 0xa4, 0xf2, 0xb4, 0xde, 0xa4, 0xe0, 0xc4, 0xb9, 0xa4, 0xa4, 0xce, 0xe3,
      0xca, 0xb8, 0xa4, 0xf2, 0xcd, 0xd1, 0xb0, 0xd5, 0xa4, 0xb7, 0xa4, 0xde, 0xa4, 0xb7, 0xa4, 0xbf, 0xa1, 0xa3, 0x20},
     "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe6\x96\x87\xe7\xab\xa0"
     "\xe3\x82\x92\xe6\xad\xa3\xe3\x81\x97\xe3\x81\x8f\xe6\xa4\x9c\xe5\x87\xba"
     "\xe3\x81\x99\xe3\x82\x8b\xe3\x81\x9f\xe3\x82\x81\xe3\x81\xab\xe3\x80\x81"
     "\xe3\x81\x84\xe3\x81\x8f\xe3\x81\xa4\xe3\x81\x8b\xe3\x81\xae\xe4\xb8\x80"
     "\xe8\x88\xac\xe7\x9a\x84\xe3\x81\xaa\xe6\xbc\xa2\xe5\xad\x97\xe3\x81\xa8"
     "\xe4\xbb\xae\xe5\x90\x8d\xe3\x82\x92\xe5\x90\xab\xe3\x82\x80\xe9\x95\xb7"
     "\xe3\x81\x84\xe4\xbe\x8b\xe6\x96\x87\xe3\x82\x92\xe7\x94\xa8\xe6\x84\x8f"
     "\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f\xe3\x80\x82\x20",
     44,
     true},
    {"gbk Simplified Chinese",
     TextEncoding::GBK,
     {0xd5, 0xe2, 0xca, 0xc7, 0xd2, 0xbb, 0xb6, 0xce, 0xd3, 0xc3, 0xd3, 0xda, 0xbc, 0xec, 0xd1, 0xe9, 0xd6, 0xd0, 0xce,
      0xc4, 0xb1, 0xe0, 0xc2, 0xeb, 0xca, 0xb6, 0xb1, 0xf0, 0xb5, 0xc4, 0xca, 0xbe, 0xc0, 0xfd, 0xce, 0xc4, 0xd7, 0xd6,
      0xa3, 0xac, 0xc6, 0xe4, 0xd6, 0xd0, 0xb0, 0xfc, 0xba, 0xac, 0xb3, 0xa3, 0xd3, 0xc3, 0xba, 0xba, 0xd7, 0xd6, 0xa1,
      0xa2, 0xb4, 0xca, 0xd3, 0xef, 0xba, 0xcd, 0xb1, 0xea, 0xb5, 0xe3, 0xb7, 0xfb, 0xba, 0xc5, 0xa1, 0xa3, 0x20},
     "\xe8\xbf\x99\xe6\x98\xaf\xe4\xb8\x80\xe6\xae\xb5\xe7\x94\xa8\xe4\xba\x8e"
     "\xe6\xa3\x80\xe9\xaa\x8c\xe4\xb8\xad\xe6\x96\x87\xe7\xbc\x96\xe7\xa0\x81"
     "\xe8\xaf\x86\xe5\x88\xab\xe7\x9a\x84\xe7\xa4\xba\xe4\xbe\x8b\xe6\x96\x87"
     "\xe5\xad\x97\xef\xbc\x8c\xe5\x85\xb6\xe4\xb8\xad\xe5\x8c\x85\xe5\x90\xab"
     "\xe5\xb8\xb8\xe7\x94\xa8\xe6\xb1\x89\xe5\xad\x97\xe3\x80\x81\xe8\xaf\x8d"
     "\xe8\xaf\xad\xe5\x92\x8c\xe6\xa0\x87\xe7\x82\xb9\xe7\xac\xa6\xe5\x8f\xb7"
     "\xe3\x80\x82\x20",
     55},
    {"big5 Traditional Chinese",
     TextEncoding::BIG5,
     {0xb3, 0x6f, 0xac, 0x4f, 0xa4, 0x40, 0xac, 0x71, 0xa5, 0xce, 0xa9, 0xf3, 0xc0, 0xcb, 0xc5, 0xe7,
      0xc1, 0x63, 0xc5, 0xe9, 0xa4, 0xa4, 0xa4, 0xe5, 0xbd, 0x73, 0xbd, 0x58, 0xc3, 0xd1, 0xa7, 0x4f,
      0xaa, 0xba, 0xbd, 0x64, 0xa8, 0xd2, 0xa4, 0xe5, 0xa6, 0x72, 0xa1, 0x41, 0xa8, 0xe4, 0xa4, 0xa4,
      0xa5, 0x5d, 0xa7, 0x74, 0xb1, 0x60, 0xa5, 0xce, 0xba, 0x7e, 0xa6, 0x72, 0xa1, 0x42, 0xb5, 0xfc,
      0xbb, 0x79, 0xa9, 0x4d, 0xbc, 0xd0, 0xc2, 0x49, 0xb2, 0xc5, 0xb8, 0xb9, 0xa1, 0x43, 0x20},
     "\xe9\x80\x99\xe6\x98\xaf\xe4\xb8\x80\xe6\xae\xb5\xe7\x94\xa8\xe6\x96\xbc"
     "\xe6\xaa\xa2\xe9\xa9\x97\xe7\xb9\x81\xe9\xab\x94\xe4\xb8\xad\xe6\x96\x87"
     "\xe7\xb7\xa8\xe7\xa2\xbc\xe8\xad\x98\xe5\x88\xa5\xe7\x9a\x84\xe7\xaf\x84"
     "\xe4\xbe\x8b\xe6\x96\x87\xe5\xad\x97\xef\xbc\x8c\xe5\x85\xb6\xe4\xb8\xad"
     "\xe5\x8c\x85\xe5\x90\xab\xe5\xb8\xb8\xe7\x94\xa8\xe6\xbc\xa2\xe5\xad\x97"
     "\xe3\x80\x81\xe8\xa9\x9e\xe8\xaa\x9e\xe5\x92\x8c\xe6\xa8\x99\xe9\xbb\x9e"
     "\xe7\xac\xa6\xe8\x99\x9f\xe3\x80\x82\x20",
     52},
    {"euc-kr Korean",
     TextEncoding::EUC_KR,
     {0xc7, 0xd1, 0xb1, 0xb9, 0xbe, 0xee, 0x20, 0xb9, 0xae, 0xc0, 0xe5, 0xc0, 0xbb, 0x20, 0xbf, 0xc3, 0xb9,
      0xd9, 0xb8, 0xa3, 0xb0, 0xd4, 0x20, 0xb0, 0xa8, 0xc1, 0xf6, 0xc7, 0xcf, 0xb1, 0xe2, 0x20, 0xc0, 0xa7,
      0xc7, 0xd8, 0x20, 0xbf, 0xa9, 0xb7, 0xaf, 0x20, 0xb0, 0xa1, 0xc1, 0xf6, 0x20, 0xc0, 0xcf, 0xb9, 0xdd,
      0xc0, 0xfb, 0xc0, 0xce, 0x20, 0xb1, 0xdb, 0xc0, 0xda, 0xbf, 0xcd, 0x20, 0xb4, 0xdc, 0xbe, 0xee, 0xb8,
      0xa6, 0x20, 0xc6, 0xf7, 0xc7, 0xd4, 0xc7, 0xd1, 0x20, 0xb1, 0xe4, 0x20, 0xbf, 0xb9, 0xb9, 0xae, 0xc0,
      0xbb, 0x20, 0xc1, 0xd8, 0xba, 0xf1, 0xc7, 0xdf, 0xbd, 0xc0, 0xb4, 0xcf, 0xb4, 0xd9, 0x2e, 0x20},
     "\xed\x95\x9c\xea\xb5\xad\xec\x96\xb4\x20\xeb\xac\xb8\xec\x9e\xa5\xec\x9d"
     "\x84\x20\xec\x98\xac\xeb\xb0\x94\xeb\xa5\xb4\xea\xb2\x8c\x20\xea\xb0\x90"
     "\xec\xa7\x80\xed\x95\x98\xea\xb8\xb0\x20\xec\x9c\x84\xed\x95\xb4\x20\xec"
     "\x97\xac\xeb\x9f\xac\x20\xea\xb0\x80\xec\xa7\x80\x20\xec\x9d\xbc\xeb\xb0"
     "\x98\xec\xa0\x81\xec\x9d\xb8\x20\xea\xb8\x80\xec\x9e\x90\xec\x99\x80\x20"
     "\xeb\x8b\xa8\xec\x96\xb4\xeb\xa5\xbc\x20\xed\x8f\xac\xed\x95\xa8\xed\x95"
     "\x9c\x20\xea\xb8\xb4\x20\xec\x98\x88\xeb\xac\xb8\xec\x9d\x84\x20\xec\xa4"
     "\x80\xeb\xb9\x84\xed\x96\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x2e\x20",
     41},
  };
  for (const auto &reference : references) {
    Bytes input;
    std::string expected;

    for (std::size_t index = 0; index < reference.repeats; ++index) {
      input.insert(input.end(), reference.bytes.begin(), reference.bytes.end());
      expected += reference.expected;
    }
    try {
      if (decode(input, reference.encoding) != expected)
        throw std::runtime_error(std::string("Explicit fixture decoded to wrong Unicode: ") + reference.name);
    } catch (const TextEncodingError &error) {
      throw std::runtime_error(std::string("Explicit fixture failed validation: ") + reference.name + ": " +
                               error.what());
    } catch (const ReaderError &error) {
      throw std::runtime_error(std::string("Explicit fixture raised an ordinary error: ") + reference.name + ": " +
                               error.what());
    }
    if (reference.expectAmbiguous) {
      // Concrete fixtures where pinned CED reports reliable=false: require
      // typed ambiguity feedback instead of accepting a guess or weakening it.
      try {
        (void)formats::decodeTextDetailed(input, TextEncoding::AUTO, {});
      } catch (const TextEncodingError &) {
        continue;
      } catch (const ReaderError &error) {
        throw std::runtime_error(std::string("AUTO fixture raised a non-encoding error: ") + reference.name + ": " +
                                 error.what());
      }
      throw std::runtime_error(std::string("AUTO fixture accepted an unreliable guess: ") + reference.name);
    }
    try {
      const auto detected = formats::decodeTextDetailed(input, TextEncoding::AUTO, {});
      if (detected.text != expected)
        throw std::runtime_error(std::string("AUTO fixture decoded to wrong Unicode: ") + reference.name);
      if (detected.info.origin != TextEncodingOrigin::DETECTED || detected.info.encoding == TextEncoding::AUTO ||
          detected.info.encoding == TextEncoding::STRICT_AUTO || textEncodingName(detected.info.encoding) == "unknown")
        throw std::runtime_error(std::string("AUTO fixture did not report a detected codec: ") + reference.name);
    } catch (const TextEncodingError &error) {
      throw std::runtime_error(std::string("AUTO fixture rejected a reliable detection: ") + reference.name + ": " +
                               error.what());
    } catch (const ReaderError &error) {
      throw std::runtime_error(std::string("AUTO fixture raised an ordinary error: ") + reference.name + ": " +
                               error.what());
    }
  }
}

void explicitChunkBoundaries() {
  struct SingleByteBoundary {
    const char *name;
    TextEncoding encoding;
    std::uint8_t byte;
    std::string expected;
  };

  const std::vector<SingleByteBoundary> singleByte{
    {"windows-1250 boundary", TextEncoding::WINDOWS_1250, 0x9a, "\xc5\xa1"},
    {"windows-874 boundary", TextEncoding::WINDOWS_874, 0xa1, "\xe0\xb8\x81"},
    {"windows-1254 boundary", TextEncoding::WINDOWS_1254, 0xfe, "\xc5\x9f"},
    {"iso-8859-2 boundary", TextEncoding::ISO_8859_2, 0xb9, "\xc5\xa1"},
    {"koi8-u boundary", TextEncoding::KOI8_U, 0xa7, "\xd1\x97"},
    {"macintosh boundary", TextEncoding::MACINTOSH, 0x8e, "\xc3\xa9"},
  };
  for (const auto &reference : singleByte) {
    Bytes input(256, 'a');

    input.push_back(reference.byte);
    input.push_back('b');
    const std::string expected = std::string(256, 'a') + reference.expected + "b";
    Limits exact;
    exact.maxExpandedBytes = expected.size();
    if (decode(input, reference.encoding, exact) != expected)
      throw std::runtime_error(std::string("Single-byte chunk boundary decoded wrong Unicode: ") + reference.name);
    Limits shortLimit = exact;
    shortLimit.maxExpandedBytes = expected.size() - 1;
    rejects(
      [&] {
        decode(input, reference.encoding, shortLimit);
      },
      ErrorCode::LIMIT_EXCEEDED);
  }

  struct MultibyteBoundary {
    const char *name;
    TextEncoding encoding;
    Bytes tail;
    std::string expectedTail;
  };

  const std::vector<MultibyteBoundary> multibyte{
    {"shift-jis chunk boundary", TextEncoding::SHIFT_JIS, {0x93, 0xfa}, "\xe6\x97\xa5"},
    {"big5 chunk boundary", TextEncoding::BIG5, {0x88, 0x62}, "\xc3\x8a\xcc\x84"},
    {"gbk chunk boundary", TextEncoding::GBK, {0xd6, 0xd0}, "\xe4\xb8\xad"},
    {"euc-jp chunk boundary", TextEncoding::EUC_JP, {0xc6, 0xfc}, "\xe6\x97\xa5"},
    {"euc-kr chunk boundary", TextEncoding::EUC_KR, {0xc7, 0xd1}, "\xed\x95\x9c"},
  };
  for (const auto &reference : multibyte) {
    Bytes input(255, 'a');

    input.insert(input.end(), reference.tail.begin(), reference.tail.end());
    input.push_back('b');
    const std::string expected = std::string(255, 'a') + reference.expectedTail + "b";
    if (decode(input, reference.encoding) != expected)
      throw std::runtime_error(std::string("Multibyte chunk boundary decoded wrong Unicode: ") + reference.name);
    Bytes truncated(255, 'a');

    truncated.push_back(reference.tail.front());
    try {
      (void)decode(truncated, reference.encoding);
      throw std::runtime_error(std::string("Truncated chunk-boundary fixture was accepted: ") + reference.name);
    } catch (const TextEncodingError &error) {
      check(error.code == ErrorCode::INVALID_DOCUMENT, "Chunk-boundary rejection category");
    }
  }

  // Exact regression: Big5 carries the first lead across the chunk boundary,
  // emits a two-scalar HKSCS pair, and finishes with another pair at global EOF.
  Bytes big5Carry(255, 'a');

  big5Carry.insert(big5Carry.end(), {0x88, 0x62});
  big5Carry.insert(big5Carry.end(), 253, 'b');
  big5Carry.insert(big5Carry.end(), {0x88, 0x62});
  const std::string big5CarryExpected =
    std::string(255, 'a') + "\xc3\x8a\xcc\x84" + std::string(253, 'b') + "\xc3\x8a\xcc\x84";
  Limits big5ExactLimit;
  big5ExactLimit.maxExpandedBytes = big5CarryExpected.size();
  if (decode(big5Carry, TextEncoding::BIG5, big5ExactLimit) != big5CarryExpected)
    throw std::runtime_error("Big5 carried HKSCS mapping at EOF decoded wrong Unicode");
  Limits big5ShortLimit = big5ExactLimit;
  big5ShortLimit.maxExpandedBytes = big5CarryExpected.size() - 1;
  rejects(
    [&] {
      decode(big5Carry, TextEncoding::BIG5, big5ShortLimit);
    },
    ErrorCode::LIMIT_EXCEEDED);
}

void bomlessUnicodeReferences() {
  struct Reference {
    const char *name;
    TextEncoding encoding;
    Bytes bytes;
    std::string expected;
  };

  const std::string cyrillicBomless = "\xd0\xa0\xd1\x83\xd1\x81\xd1\x81\xd0\xba\xd0\xb8\xd0\xb9\x20\xd1\x82\xd0"
                                      "\xb5\xd0\xba\xd1\x81\xd1\x82\x20\xd0\xb1\xd0\xb5\xd0\xb7\x20\xd0\xbc\xd0"
                                      "\xb5\xd1\x82\xd0\xba\xd0\xb8\x20\xd0\xbf\xd0\xbe\xd1\x80\xd1\x8f\xd0\xb4"
                                      "\xd0\xba\xd0\xb0\x20\xd0\xb1\xd0\xb0\xd0\xb9\xd1\x82\xd0\xbe\xd0\xb2\x20"
                                      "\xd0\xbf\xd1\x80\xd0\xbe\xd0\xb2\xd0\xb5\xd1\x80\xd1\x8f\xd0\xb5\xd1\x82"
                                      "\xd1\x81\xd1\x8f\x20\xd1\x82\xd0\xbe\xd0\xbb\xd1\x8c\xd0\xba\xd0\xbe\x20"
                                      "\xd0\xbf\xd0\xbe\x20\xd1\x81\xd1\x82\xd1\x80\xd1\x83\xd0\xba\xd1\x82\xd1"
                                      "\x83\xd1\x80\xd0\xb5\x20\xd0\xb1\xd0\xb0\xd0\xb9\xd1\x82\xd0\xbe\xd0\xb2"
                                      "\x2e";
  const std::string chineseBomless = "\xe4\xb8\xad\xe6\x96\x87\xe6\x96\x87\xe6\x9c\xac\xe5\x9c\xa8\xe6\xb2\xa1"
                                     "\xe6\x9c\x89\xe5\xad\x97\xe8\x8a\x82\xe9\xa1\xba\xe5\xba\x8f\xe6\xa0\x87"
                                     "\xe8\xae\xb0\xe6\x97\xb6\xe4\xbb\x8d\xe7\x84\xb6\xe5\x8f\xaf\xe4\xbb\xa5"
                                     "\xe4\xbe\x9d\xe6\x8d\xae\xe9\x9b\xb6\xe5\xad\x97\xe8\x8a\x82\xe5\x88\x86"
                                     "\xe5\xb8\x83\xe8\xbf\x9b\xe8\xa1\x8c\xe8\xaf\x86\xe5\x88\xab\xe3\x80\x82";
  const std::vector<Reference> references{
    {"UTF-16LE Cyrillic",
     TextEncoding::UTF16_LE,
     {0x20, 0x04, 0x43, 0x04, 0x41, 0x04, 0x41, 0x04, 0x3a, 0x04, 0x38, 0x04, 0x39, 0x04, 0x20, 0x00, 0x42, 0x04,
      0x35, 0x04, 0x3a, 0x04, 0x41, 0x04, 0x42, 0x04, 0x20, 0x00, 0x31, 0x04, 0x35, 0x04, 0x37, 0x04, 0x20, 0x00,
      0x3c, 0x04, 0x35, 0x04, 0x42, 0x04, 0x3a, 0x04, 0x38, 0x04, 0x20, 0x00, 0x3f, 0x04, 0x3e, 0x04, 0x40, 0x04,
      0x4f, 0x04, 0x34, 0x04, 0x3a, 0x04, 0x30, 0x04, 0x20, 0x00, 0x31, 0x04, 0x30, 0x04, 0x39, 0x04, 0x42, 0x04,
      0x3e, 0x04, 0x32, 0x04, 0x20, 0x00, 0x3f, 0x04, 0x40, 0x04, 0x3e, 0x04, 0x32, 0x04, 0x35, 0x04, 0x40, 0x04,
      0x4f, 0x04, 0x35, 0x04, 0x42, 0x04, 0x41, 0x04, 0x4f, 0x04, 0x20, 0x00, 0x42, 0x04, 0x3e, 0x04, 0x3b, 0x04,
      0x4c, 0x04, 0x3a, 0x04, 0x3e, 0x04, 0x20, 0x00, 0x3f, 0x04, 0x3e, 0x04, 0x20, 0x00, 0x41, 0x04, 0x42, 0x04,
      0x40, 0x04, 0x43, 0x04, 0x3a, 0x04, 0x42, 0x04, 0x43, 0x04, 0x40, 0x04, 0x35, 0x04, 0x20, 0x00, 0x31, 0x04,
      0x30, 0x04, 0x39, 0x04, 0x42, 0x04, 0x3e, 0x04, 0x32, 0x04, 0x2e, 0x00},
     cyrillicBomless},
    {"UTF-16BE Cyrillic",
     TextEncoding::UTF16_BE,
     {0x04, 0x20, 0x04, 0x43, 0x04, 0x41, 0x04, 0x41, 0x04, 0x3a, 0x04, 0x38, 0x04, 0x39, 0x00, 0x20, 0x04, 0x42,
      0x04, 0x35, 0x04, 0x3a, 0x04, 0x41, 0x04, 0x42, 0x00, 0x20, 0x04, 0x31, 0x04, 0x35, 0x04, 0x37, 0x00, 0x20,
      0x04, 0x3c, 0x04, 0x35, 0x04, 0x42, 0x04, 0x3a, 0x04, 0x38, 0x00, 0x20, 0x04, 0x3f, 0x04, 0x3e, 0x04, 0x40,
      0x04, 0x4f, 0x04, 0x34, 0x04, 0x3a, 0x04, 0x30, 0x00, 0x20, 0x04, 0x31, 0x04, 0x30, 0x04, 0x39, 0x04, 0x42,
      0x04, 0x3e, 0x04, 0x32, 0x00, 0x20, 0x04, 0x3f, 0x04, 0x40, 0x04, 0x3e, 0x04, 0x32, 0x04, 0x35, 0x04, 0x40,
      0x04, 0x4f, 0x04, 0x35, 0x04, 0x42, 0x04, 0x41, 0x04, 0x4f, 0x00, 0x20, 0x04, 0x42, 0x04, 0x3e, 0x04, 0x3b,
      0x04, 0x4c, 0x04, 0x3a, 0x04, 0x3e, 0x00, 0x20, 0x04, 0x3f, 0x04, 0x3e, 0x00, 0x20, 0x04, 0x41, 0x04, 0x42,
      0x04, 0x40, 0x04, 0x43, 0x04, 0x3a, 0x04, 0x42, 0x04, 0x43, 0x04, 0x40, 0x04, 0x35, 0x00, 0x20, 0x04, 0x31,
      0x04, 0x30, 0x04, 0x39, 0x04, 0x42, 0x04, 0x3e, 0x04, 0x32, 0x00, 0x2e},
     cyrillicBomless},
    {"UTF-32LE CJK",
     TextEncoding::UTF32_LE,
     {0x2d, 0x4e, 0x00, 0x00, 0x87, 0x65, 0x00, 0x00, 0x87, 0x65, 0x00, 0x00, 0x2c, 0x67, 0x00, 0x00, 0x28, 0x57,
      0x00, 0x00, 0xa1, 0x6c, 0x00, 0x00, 0x09, 0x67, 0x00, 0x00, 0x57, 0x5b, 0x00, 0x00, 0x82, 0x82, 0x00, 0x00,
      0x7a, 0x98, 0x00, 0x00, 0x8f, 0x5e, 0x00, 0x00, 0x07, 0x68, 0x00, 0x00, 0xb0, 0x8b, 0x00, 0x00, 0xf6, 0x65,
      0x00, 0x00, 0xcd, 0x4e, 0x00, 0x00, 0x36, 0x71, 0x00, 0x00, 0xef, 0x53, 0x00, 0x00, 0xe5, 0x4e, 0x00, 0x00,
      0x9d, 0x4f, 0x00, 0x00, 0x6e, 0x63, 0x00, 0x00, 0xf6, 0x96, 0x00, 0x00, 0x57, 0x5b, 0x00, 0x00, 0x82, 0x82,
      0x00, 0x00, 0x06, 0x52, 0x00, 0x00, 0x03, 0x5e, 0x00, 0x00, 0xdb, 0x8f, 0x00, 0x00, 0x4c, 0x88, 0x00, 0x00,
      0xc6, 0x8b, 0x00, 0x00, 0x2b, 0x52, 0x00, 0x00, 0x02, 0x30, 0x00, 0x00},
     chineseBomless},
    {"UTF-32BE CJK",
     TextEncoding::UTF32_BE,
     {0x00, 0x00, 0x4e, 0x2d, 0x00, 0x00, 0x65, 0x87, 0x00, 0x00, 0x65, 0x87, 0x00, 0x00, 0x67, 0x2c, 0x00, 0x00,
      0x57, 0x28, 0x00, 0x00, 0x6c, 0xa1, 0x00, 0x00, 0x67, 0x09, 0x00, 0x00, 0x5b, 0x57, 0x00, 0x00, 0x82, 0x82,
      0x00, 0x00, 0x98, 0x7a, 0x00, 0x00, 0x5e, 0x8f, 0x00, 0x00, 0x68, 0x07, 0x00, 0x00, 0x8b, 0xb0, 0x00, 0x00,
      0x65, 0xf6, 0x00, 0x00, 0x4e, 0xcd, 0x00, 0x00, 0x71, 0x36, 0x00, 0x00, 0x53, 0xef, 0x00, 0x00, 0x4e, 0xe5,
      0x00, 0x00, 0x4f, 0x9d, 0x00, 0x00, 0x63, 0x6e, 0x00, 0x00, 0x96, 0xf6, 0x00, 0x00, 0x5b, 0x57, 0x00, 0x00,
      0x82, 0x82, 0x00, 0x00, 0x52, 0x06, 0x00, 0x00, 0x5e, 0x03, 0x00, 0x00, 0x8f, 0xdb, 0x00, 0x00, 0x88, 0x4c,
      0x00, 0x00, 0x8b, 0xc6, 0x00, 0x00, 0x52, 0x2b, 0x00, 0x00, 0x30, 0x02},
     chineseBomless},
  };
  for (const auto &reference : references) {
    check(decode(reference.bytes, reference.encoding) == reference.expected, "BOMless fixture matches explicit codec");
    const auto detected = formats::decodeTextDetailed(reference.bytes, TextEncoding::AUTO, {});
    if (detected.text != reference.expected || detected.info.encoding != reference.encoding ||
        detected.info.origin != TextEncodingOrigin::DETECTED)
      throw std::runtime_error(std::string("BOMless Unicode fixture failed: ") + reference.name);
  }
}

void automaticRejections() {
  const std::string privet = "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82";
  const Bytes cp866Short{0x8f, 0xe0, 0xa8, 0xa2, 0xa5, 0xe2};
  const Bytes koi8Short{0xf0, 0xd2, 0xc9, 0xd7, 0xc5, 0xd4};
  check(decode(cp866Short, TextEncoding::CP866) == privet, "CP866 short reference");
  check(decode(koi8Short, TextEncoding::KOI8_R) == privet, "KOI8-R short reference");
  for (const auto *bytes : {&cp866Short, &koi8Short}) {
    try {
      (void)decode(*bytes);
      throw std::runtime_error("Short ambiguous legacy input was accepted");
    } catch (const TextEncodingError &) {
    }
  }
  const Bytes png{0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52};
  rejects(
    [&] {
      decode(png);
    },
    ErrorCode::INVALID_DOCUMENT);
  try {
    (void)decode(png);
    throw std::runtime_error("Binary NUL was accepted");
  } catch (const TextEncodingError &) {
    throw std::runtime_error("Binary NUL triggered an encoding retry");
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::INVALID_DOCUMENT, "Binary rejection category");
  }
  const Bytes jpeg{0xff, 0xd8, 0xff, 0xe0, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48};
  try {
    (void)decode(jpeg);
    throw std::runtime_error("Binary signature without NUL was accepted");
  } catch (const TextEncodingError &) {
  }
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

  check(!loadBook(xhtml, {}, explicitOptions).textDecoding,
        "XHTML keeps XML encoding rules and no standalone metadata");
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
  const std::string source = "  Author\r\n"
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
  const std::vector<std::string> lines{"  Author",
                                       "     Title",
                                       "",
                                       "     First  paragraph starts with an indent and  repeated spaces.",
                                       "A soft source wrap follows this first line.",
                                       "     Second paragraph starts with five spaces.",
                                       "\tA tabbed continuation.",
                                       "     Uniform margin remains.",
                                       "     Another uniform margin.",
                                       "  A verse line,",
                                       "       A shorter line!",
                                       "\xd0\x9b\xd1\x83\xd0\xbd\xd0\xb0,"};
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

  check(
    reflow.textLayout && reflow.textLayout->mode == TextMode::REFLOW && !reflow.textLayout->automatic &&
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
    automaticLegacyReferences();
    explicitChunkBoundaries();
    bomlessUnicodeReferences();
    automaticRejections();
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
