// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../include/reader/delimited_text.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace reader;
using Records = std::vector<DelimitedTextRecord>;

std::span<const std::uint8_t> asBytes(std::string_view text) {
  if (text.empty())
    return {};

  return {reinterpret_cast<const std::uint8_t *>(text.data()), text.size()};
}

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

void checkRecords(const Records &actual, const Records &expected, const char *message) {
  if (actual != expected)
    throw std::runtime_error(std::string(message) + ": records differ");
}

void rejects(const std::function<void()> &call, ErrorCode code, const char *message) {
  try {
    call();
  } catch (const ReaderError &error) {
    check(error.code == code, message);
    check(error.what() != nullptr && *error.what() != '\0', "ReaderError must have a diagnostic");
    return;
  } catch (const std::exception &error) {
    throw std::runtime_error(std::string(message) + ": unexpected exception: " + error.what());
  }

  throw std::runtime_error(std::string(message) + ": expected ReaderError");
}

void rejectsMentioning(const std::function<void()> &call, ErrorCode code, std::string_view fragment,
                       const char *message) {
  try {
    call();
  } catch (const ReaderError &error) {
    check(error.code == code, message);
    const std::string_view diagnostic(error.what());
    check(diagnostic.find(fragment) != std::string_view::npos, message);
    return;
  } catch (const std::exception &error) {
    throw std::runtime_error(std::string(message) + ": unexpected exception: " + error.what());
  }

  throw std::runtime_error(std::string(message) + ": expected ReaderError");
}

Records parse(std::string_view text, DelimitedTextDelimiter delimiter = DelimitedTextDelimiter::COMMA,
              DelimitedTextLimits limits = {}) {
  Records records;
  DelimitedTextParser parser(
    delimiter,
    [&records](DelimitedTextRecord record) {
      records.push_back(std::move(record));
    },
    limits);
  parser.feed(asBytes(text));
  parser.finish();
  return records;
}

void knownCsvAndTsv() {
  const std::string csv = " name , note ,value\r\n"
                          " Alice ,\"hello, world\",\r\n"
                          "\" spaced \",\"line1\nline2\",=1+1\r\n"
                          "Bob,,\"quoted \"\"word\"\"\"\n"
                          "tail,,\r\n";
  const Records expectedCsv = {
    {" name ", " note ", "value"},
    {" Alice ", "hello, world", ""},
    {" spaced ", "line1\nline2", "=1+1"},
    {"Bob", "", "quoted \"word\""},
    {"tail", "", ""},
  };
  checkRecords(parse(csv), expectedCsv, "Known CSV");

  const std::string tsv = "name\tnote\r\n"
                          "Alice\t\"tab\tinside,comma\"\r\n"
                          "\tempty-first\t\"\"\n"
                          "last\t\t";
  const Records expectedTsv = {
    {"name", "note"},
    {"Alice", "tab\tinside,comma"},
    {"", "empty-first", ""},
    {"last", "", ""},
  };
  checkRecords(parse(tsv, DelimitedTextDelimiter::TAB), expectedTsv, "Known TSV");

  checkRecords(parse("a,b\tc"), Records{{"a", "b\tc"}}, "Comma delimiter keeps tab as data");
  checkRecords(parse("a,b\tc", DelimitedTextDelimiter::TAB), Records{{"a,b", "c"}},
               "Tab delimiter keeps comma as data");
  checkRecords(parse("  a  ,\" b \",=1+1"), Records{{"  a  ", " b ", "=1+1"}},
               "Preserve spaces, formula text, and quoted payload");
}

void everyChunkSplit() {
  const std::string sample = "id,text,flag\r\n"
                             "\"1\",\"line1\r\nline2 \"\"quoted\"\" \xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 "
                             "\xf0\x9f\x98\x80\",\"a,b\"\r\n"
                             "2,\"tail\rline\",\r"
                             "3,\"plain\"\n";
  const Records expected = {
    {"id", "text", "flag"},
    {"1", "line1\r\nline2 \"quoted\" \xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 \xf0\x9f\x98\x80", "a,b"},
    {"2", "tail\rline", ""},
    {"3", "plain"},
  };
  const std::string_view view(sample);

  checkRecords(parse(sample), expected, "Multiline sample in one chunk");

  for (std::size_t split = 0; split <= sample.size(); ++split) {
    Records records;
    DelimitedTextParser parser(DelimitedTextDelimiter::COMMA, [&records](DelimitedTextRecord record) {
      records.push_back(std::move(record));
    });
    parser.feed(asBytes(view.substr(0, split)));
    parser.feed(asBytes(view.substr(split)));
    parser.finish();
    checkRecords(records, expected, "Two-chunk split at every byte boundary");
  }

  Records bytewise;
  DelimitedTextParser byteParser(DelimitedTextDelimiter::COMMA, [&bytewise](DelimitedTextRecord record) {
    bytewise.push_back(std::move(record));
  });

  for (const char byte : sample) {
    const auto raw = static_cast<std::uint8_t>(byte);
    byteParser.feed(std::span<const std::uint8_t>(&raw, 1));
  }

  byteParser.finish();
  checkRecords(bytewise, expected, "One-byte chunks");
}

void emptyAndEof() {
  check(parse("").empty(), "Empty file yields no records");

  Records emptyChunkRecords;
  DelimitedTextParser emptyChunkParser(DelimitedTextDelimiter::COMMA, [&emptyChunkRecords](DelimitedTextRecord record) {
    emptyChunkRecords.push_back(std::move(record));
  });
  emptyChunkParser.feed({});
  emptyChunkParser.feed(asBytes(""));
  emptyChunkParser.finish();
  check(emptyChunkRecords.empty(), "Empty chunks yield no records");

  checkRecords(parse("\n"), Records{{""}}, "LF blank line");
  checkRecords(parse("\r\n"), Records{{""}}, "CRLF blank line");
  checkRecords(parse("\r"), Records{{""}}, "CR blank line");
  checkRecords(parse("\n\n"), Records{{""}, {""}}, "Two LF blank lines");
  checkRecords(parse("\r\n\r\n"), Records{{""}, {""}}, "Two CRLF blank lines");
  checkRecords(parse("\r\r"), Records{{""}, {""}}, "Two CR blank lines");

  checkRecords(parse("a,b\n"), Records{{"a", "b"}}, "Final LF adds no record");
  checkRecords(parse("a,b\r\n"), Records{{"a", "b"}}, "Final CRLF adds no record");
  checkRecords(parse("a,b\r"), Records{{"a", "b"}}, "Final CR adds no record");
  checkRecords(parse("a,b"), Records{{"a", "b"}}, "EOF terminates final record");

  checkRecords(parse("a\n\nb\n"), Records{{"a"}, {""}, {"b"}}, "Blank line between records");
  checkRecords(parse(",\n"), Records{{"", ""}}, "Delimiter-only record");
  checkRecords(parse("a,\n"), Records{{"a", ""}}, "Trailing delimiter record at newline");
  checkRecords(parse("\"\"\n"), Records{{""}}, "Quoted empty record");
  checkRecords(parse("a\rb\nc\r\nd"), Records{{"a"}, {"b"}, {"c"}, {"d"}}, "Mixed CR, LF, and CRLF boundaries");
}

void invalidInput() {
  rejects(
    [] {
      parse("a\"b");
    },
    ErrorCode::INVALID_DOCUMENT, "Quote inside unquoted field");
  rejects(
    [] {
      parse("\"a\"b");
    },
    ErrorCode::INVALID_DOCUMENT, "Data after closing quote");
  rejects(
    [] {
      parse("\"a\" ,b");
    },
    ErrorCode::INVALID_DOCUMENT, "Space after closing quote");
  rejects(
    [] {
      parse(" \"a\"");
    },
    ErrorCode::INVALID_DOCUMENT, "Leading space before quote");
  rejects(
    [] {
      parse("a,b\"c");
    },
    ErrorCode::INVALID_DOCUMENT, "Quote later in unquoted field");

  rejectsMentioning(
    [] {
      parse("\"a");
    },
    ErrorCode::INVALID_DOCUMENT, "unterminated", "Unterminated quote at EOF");
  rejects(
    [] {
      parse("\"a\"\"b");
    },
    ErrorCode::INVALID_DOCUMENT, "Unterminated quote after escaped quote");
  rejects(
    [] {
      parse("a,\"line1\nline2");
    },
    ErrorCode::INVALID_DOCUMENT, "Unterminated multiline quote");

  rejects(
    [&] {
      Records records;
      DelimitedTextParser parser(DelimitedTextDelimiter::COMMA, [&records](DelimitedTextRecord record) {
        records.push_back(std::move(record));
      });
      parser.feed(asBytes("\"a"));
      parser.feed(asBytes("\"\"b"));
      parser.finish();
    },
    ErrorCode::INVALID_DOCUMENT, "Unterminated quote across chunks");

  rejectsMentioning(
    [] {
      parse(std::string_view("a\0b", 3));
    },
    ErrorCode::INVALID_DOCUMENT, "NUL", "NUL in unquoted field");
  rejectsMentioning(
    [] {
      parse(std::string_view("\"a\0b\"", 5));
    },
    ErrorCode::INVALID_DOCUMENT, "NUL", "NUL in quoted field");
  rejectsMentioning(
    [] {
      parse(std::string_view("\0", 1));
    },
    ErrorCode::INVALID_DOCUMENT, "NUL", "NUL as input");
  rejectsMentioning(
    [&] {
      DelimitedTextParser parser(DelimitedTextDelimiter::COMMA, [](DelimitedTextRecord) {
      });
      parser.feed(asBytes("a"));
      parser.feed(asBytes(std::string_view("\0", 1)));
    },
    ErrorCode::INVALID_DOCUMENT, "NUL", "NUL in later chunk");
}

void exactLimits() {
  DelimitedTextLimits limits;
  limits.maxFieldBytes = 3;
  checkRecords(parse("abc", DelimitedTextDelimiter::COMMA, limits), Records{{"abc"}}, "Field exact limit");
  checkRecords(parse("\"abc\"", DelimitedTextDelimiter::COMMA, limits), Records{{"abc"}}, "Quoted field exact limit");
  checkRecords(parse("\"a\"\"b\"", DelimitedTextDelimiter::COMMA, limits), Records{{"a\"b"}},
               "Escaped quote counts decoded payload");
  rejects(
    [&] {
      parse("abcd", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Unquoted field exceeds limit");
  rejects(
    [&] {
      parse("\"abcd\"", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Quoted field exceeds limit");

  limits.maxFieldBytes = 2;
  rejects(
    [&] {
      parse("\"a\"\"b\"", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Escaped quote payload exceeds limit");
  checkRecords(parse("\xc3\xa9", DelimitedTextDelimiter::COMMA, limits), Records{{"\xc3\xa9"}},
               "UTF-8 field bytes exact limit");
  limits.maxFieldBytes = 1;
  rejects(
    [&] {
      parse("\xc3\xa9", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "UTF-8 field byte limit");
  limits.maxFieldBytes = 4;
  checkRecords(parse(" a  ", DelimitedTextDelimiter::COMMA, limits), Records{{" a  "}},
               "Spaces count toward field limit");

  limits = {};
  limits.maxRecordBytes = 5;
  checkRecords(parse("ab,cd\n", DelimitedTextDelimiter::COMMA, limits), Records{{"ab", "cd"}},
               "Record exact limit excludes LF");
  checkRecords(parse("ab,cd\r\n", DelimitedTextDelimiter::COMMA, limits), Records{{"ab", "cd"}},
               "Record exact limit excludes CRLF");
  rejects(
    [&] {
      parse("abc,cd\n", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Record exceeds limit");
  rejects(
    [&] {
      parse("ab,cde", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Final record exceeds limit");
  limits.maxRecordBytes = 1;
  checkRecords(parse("\n", DelimitedTextDelimiter::COMMA, limits), Records{{""}},
               "Blank line uses zero raw record bytes");

  limits.maxRecordBytes = 6;
  checkRecords(parse("\"a\r\nb\"", DelimitedTextDelimiter::COMMA, limits), Records{{"a\r\nb"}},
               "Quoted CRLF counts toward record bytes");
  limits.maxRecordBytes = 5;
  rejects(
    [&] {
      parse("\"a\r\nb\"", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Quoted CRLF record exceeds limit");
  limits.maxRecordBytes = 6;
  checkRecords(parse("\"a\"\"b\"", DelimitedTextDelimiter::COMMA, limits), Records{{"a\"b"}},
               "Quote syntax counts toward raw record bytes");
  limits.maxRecordBytes = 5;
  rejects(
    [&] {
      parse("\"a\"\"b\"", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Quote syntax record exceeds limit");

  limits = {};
  limits.maxColumns = 2;
  checkRecords(parse("a,b", DelimitedTextDelimiter::COMMA, limits), Records{{"a", "b"}}, "Columns exact limit");
  checkRecords(parse("a,", DelimitedTextDelimiter::COMMA, limits), Records{{"a", ""}},
               "Trailing empty column exact limit");
  checkRecords(parse("\"a\",\"b\"", DelimitedTextDelimiter::COMMA, limits), Records{{"a", "b"}},
               "Quoted columns exact limit");
  rejects(
    [&] {
      parse("a,b,c", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Columns exceed limit");
  rejects(
    [&] {
      parse("a,b,", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Trailing delimiter exceeds column limit");
  limits.maxColumns = 1;
  checkRecords(parse("\n", DelimitedTextDelimiter::COMMA, limits), Records{{""}}, "Blank line one column");
  checkRecords(parse("a", DelimitedTextDelimiter::COMMA, limits), Records{{"a"}}, "Single column exact limit");
  rejects(
    [&] {
      parse(",", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Delimiter starts second column");
  rejects(
    [&] {
      parse("a,", DelimitedTextDelimiter::COMMA, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Trailing empty second column");

  limits = {};
  limits.maxFieldBytes = 3;
  rejects(
    [&] {
      DelimitedTextParser parser(
        DelimitedTextDelimiter::COMMA,
        [](DelimitedTextRecord) {
        },
        limits);
      parser.feed(asBytes("abc"));
      parser.feed(asBytes("d"));
    },
    ErrorCode::LIMIT_EXCEEDED, "Field limit enforced incrementally across chunks");

  limits = {};
  limits.maxRecordBytes = 5;
  rejects(
    [&] {
      DelimitedTextParser parser(
        DelimitedTextDelimiter::COMMA,
        [](DelimitedTextRecord) {
        },
        limits);
      parser.feed(asBytes("ab,cd"));
      parser.feed(asBytes("x"));
    },
    ErrorCode::LIMIT_EXCEEDED, "Record limit enforced incrementally across chunks");

  const DelimitedTextLimits defaults;
  check(defaults.maxFieldBytes > 0 && defaults.maxRecordBytes >= defaults.maxFieldBytes && defaults.maxColumns > 0,
        "Positive finite default limits");

  DelimitedTextLimits invalid;
  invalid.maxFieldBytes = 0;
  rejects(
    [&] {
      DelimitedTextParser parser(
        DelimitedTextDelimiter::COMMA,
        [](DelimitedTextRecord) {
        },
        invalid);
    },
    ErrorCode::INVALID_DOCUMENT, "Zero field limit rejected");
  invalid = {};
  invalid.maxRecordBytes = 0;
  rejects(
    [&] {
      DelimitedTextParser parser(
        DelimitedTextDelimiter::COMMA,
        [](DelimitedTextRecord) {
        },
        invalid);
    },
    ErrorCode::INVALID_DOCUMENT, "Zero record limit rejected");
  invalid = {};
  invalid.maxColumns = 0;
  rejects(
    [&] {
      DelimitedTextParser parser(
        DelimitedTextDelimiter::COMMA,
        [](DelimitedTextRecord) {
        },
        invalid);
    },
    ErrorCode::INVALID_DOCUMENT, "Zero column limit rejected");
  rejects(
    [] {
      DelimitedTextParser parser(DelimitedTextDelimiter::COMMA, DelimitedTextSink{});
    },
    ErrorCode::INVALID_DOCUMENT, "Empty sink rejected");
  rejects(
    [] {
      DelimitedTextParser parser(static_cast<DelimitedTextDelimiter>(42), [](DelimitedTextRecord) {
      });
    },
    ErrorCode::INVALID_DOCUMENT, "Unknown delimiter rejected");
}

void ownershipAndPolicy() {
  Records records;
  {
    DelimitedTextParser parser(DelimitedTextDelimiter::COMMA, [&records](DelimitedTextRecord record) {
      records.push_back(std::move(record));
    });
    std::string chunk = "last,cell";
    parser.feed(asBytes(chunk));
    chunk.assign(chunk.size(), 'X');
    parser.finish();
  }
  checkRecords(records, Records{{"last", "cell"}}, "Parser copies chunk data before later mutation and destruction");

  records.clear();
  {
    std::string line = "\"owned, text\",value\n";
    DelimitedTextParser parser(DelimitedTextDelimiter::COMMA, [&records](DelimitedTextRecord record) {
      records.push_back(std::move(record));
    });
    parser.feed(asBytes(line));
    line.assign(line.size(), 'X');
    parser.finish();
  }
  checkRecords(records, Records{{"owned, text", "value"}}, "Sink-retained records survive source mutation");

  Records once;
  DelimitedTextParser finishedParser(DelimitedTextDelimiter::COMMA, [&once](DelimitedTextRecord record) {
    once.push_back(std::move(record));
  });
  finishedParser.feed(asBytes("a\n"));
  finishedParser.finish();
  rejects(
    [&] {
      finishedParser.feed(asBytes("b\n"));
    },
    ErrorCode::INVALID_DOCUMENT, "Feed after finish rejected");
  rejects(
    [&] {
      finishedParser.finish();
    },
    ErrorCode::INVALID_DOCUMENT, "Second finish rejected");
  checkRecords(once, Records{{"a"}}, "Post-finish rejection emits nothing further");

  bool reentrantRejected = false;
  Records reentrantRecords;
  DelimitedTextParser *activeParser = nullptr;
  DelimitedTextParser reentrantParser(DelimitedTextDelimiter::COMMA, [&](DelimitedTextRecord record) {
    reentrantRecords.push_back(std::move(record));

    try {
      activeParser->feed(asBytes("x"));
    } catch (const ReaderError &error) {
      reentrantRejected = error.code == ErrorCode::INVALID_DOCUMENT;
    }
  });
  activeParser = &reentrantParser;
  reentrantParser.feed(asBytes("a\nb\n"));
  reentrantParser.finish();
  check(reentrantRejected, "Reentrant feed rejected");
  checkRecords(reentrantRecords, Records{{"a"}, {"b"}}, "Reentrant rejection preserves outer stream");

  DelimitedTextParser failingParser(DelimitedTextDelimiter::COMMA, [](DelimitedTextRecord) {
    throw std::runtime_error("sink failure");
  });
  bool sinkThrew = false;

  try {
    failingParser.feed(asBytes("a\n"));
  } catch (const std::runtime_error &error) {
    sinkThrew = std::string_view(error.what()) == "sink failure";
  }

  check(sinkThrew, "Sink exception propagates");
  rejects(
    [&] {
      failingParser.feed(asBytes("b\n"));
    },
    ErrorCode::INVALID_DOCUMENT, "Failed parser rejects further feed");
  rejects(
    [&] {
      failingParser.finish();
    },
    ErrorCode::INVALID_DOCUMENT, "Failed parser rejects finish");
}
} // namespace

int main() {
  try {
    knownCsvAndTsv();
    everyChunkSplit();
    emptyAndEof();
    invalidInput();
    exactLimits();
    ownershipAndPolicy();
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
