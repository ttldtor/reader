// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../src/formats/plain_text.hpp"
#include <functional>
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
  auto reflow = formats::loadText(input, {}, {});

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
  check(block(formats::loadText(Bytes{'a', '\n', 'b'}, {}, limits), 0) == "a b", "Exact paragraph limit");
  limits.maxTextParagraphBytes = 2;
  rejects(
    [&] {
      formats::loadText(Bytes{'a', '\n', 'b'}, {}, limits);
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
    errors();
    paragraphs();
    limits();
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
