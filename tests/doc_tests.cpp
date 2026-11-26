// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/document.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <functional>
#include <iostream>
#include <span>

namespace reader::formats {
Document loadDoc(const std::vector<std::uint8_t> &bytes, const Limits &limits);
}

namespace {
using namespace reader;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint32_t FREE = 0xffffffff;
constexpr std::uint32_t END = 0xfffffffe;
constexpr std::size_t TEXT_OFFSET = 1024;
constexpr std::size_t FIB_PAIRS = 154;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void put16(Bytes &bytes, std::size_t pos, std::uint16_t value) {
  bytes.at(pos) = static_cast<std::uint8_t>(value);
  bytes.at(pos + 1) = static_cast<std::uint8_t>(value >> 8);
}

void put32(Bytes &bytes, std::size_t pos, std::uint32_t value) {
  put16(bytes, pos, static_cast<std::uint16_t>(value));
  put16(bytes, pos + 2, static_cast<std::uint16_t>(value >> 16));
}

void add16(Bytes &bytes, std::uint16_t value) {
  bytes.push_back(static_cast<std::uint8_t>(value));
  bytes.push_back(static_cast<std::uint8_t>(value >> 8));
}

void add32(Bytes &bytes, std::uint32_t value) {
  add16(bytes, static_cast<std::uint16_t>(value));
  add16(bytes, static_cast<std::uint16_t>(value >> 16));
}

// Original minimal FIB/CLX/FKP/CFB structures assembled from MS-DOC and MS-CFB.
// No file or byte range is copied from an external implementation or book corpus.
struct Fixture {
  Bytes word = Bytes(8192);
  Bytes table = Bytes(4096);
  std::uint32_t characters{};
  std::size_t tableNext{512};

  explicit Fixture(std::u16string_view text = u"Original DOC\r") {
    put16(word, 0, 0xa5ec);
    put16(word, 2, 0xc1);
    put16(word, 10, 0x204);
    put16(word, 32, 14);
    put16(word, 62, 22);
    put32(word, 64, static_cast<std::uint32_t>(word.size()));
    put16(word, 152, 93);
    characters = static_cast<std::uint32_t>(text.size());
    put32(word, 76, characters);

    for (std::size_t index = 0; index < text.size(); ++index) {
      put16(word, TEXT_OFFSET + index * 2, text[index]);
    }

    pieces({characters}, false);
  }

  void pair(std::size_t index, std::size_t offset, std::size_t length) {
    put32(word, FIB_PAIRS + index * 8, static_cast<std::uint32_t>(offset));
    put32(word, FIB_PAIRS + index * 8 + 4, static_cast<std::uint32_t>(length));
  }

  void part(std::size_t index, const Bytes &value) {
    check(tableNext + value.size() <= table.size(), "Test table stream overflow");
    std::copy(value.begin(), value.end(), table.begin() + static_cast<std::ptrdiff_t>(tableNext));
    pair(index, tableNext, value.size());
    tableNext += value.size();
  }

  void pieces(std::initializer_list<std::uint32_t> ends, bool compressed) {
    Bytes plc;

    add32(plc, 0);

    for (const auto end : ends) {
      add32(plc, end);
    }

    std::uint32_t begin{};

    for (const auto end : ends) {
      add16(plc, 0);
      add32(plc, compressed ? (TEXT_OFFSET + begin) * 2U | 0x40000000U : TEXT_OFFSET + begin * 2U);
      add16(plc, 0);
      begin = end;
    }

    table[0] = 2;
    put32(table, 1, static_cast<std::uint32_t>(plc.size()));
    std::copy(plc.begin(), plc.end(), table.begin() + 5);
    pair(33, 0, 5 + plc.size());
  }

  void formatting(bool paragraph, const Bytes &properties) {
    const std::size_t page = paragraph ? 9 : 8;
    const auto offset = page * 512;

    put32(word, offset, TEXT_OFFSET);
    put32(word, offset + 4, TEXT_OFFSET + characters * 2);
    word[offset + 8] = 100;
    word[offset + 511] = 1;

    if (paragraph) {
      word[offset + 200] = 0;
      word[offset + 201] = static_cast<std::uint8_t>((properties.size() + 3) / 2);
      put16(word, offset + 202, 0);
      std::copy(properties.begin(), properties.end(), word.begin() + static_cast<std::ptrdiff_t>(offset + 204));
    } else {
      word[offset + 200] = static_cast<std::uint8_t>(properties.size());
      std::copy(properties.begin(), properties.end(), word.begin() + static_cast<std::ptrdiff_t>(offset + 201));
    }

    Bytes plc;

    add32(plc, TEXT_OFFSET);
    add32(plc, TEXT_OFFSET + characters * 2);
    add32(plc, static_cast<std::uint32_t>(page));
    part(paragraph ? 13 : 12, plc);
  }

  Bytes container() const {
    Bytes bytes(27 * 512);
    constexpr std::array<std::uint8_t, 8> SIGNATURE = {0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};

    std::copy(SIGNATURE.begin(), SIGNATURE.end(), bytes.begin());
    put16(bytes, 24, 0x3e);
    put16(bytes, 26, 3);
    put16(bytes, 28, 0xfffe);
    put16(bytes, 30, 9);
    put16(bytes, 32, 6);
    put32(bytes, 44, 1);
    put32(bytes, 48, 1);
    put32(bytes, 56, 4096);
    put32(bytes, 60, END);
    put32(bytes, 68, END);

    for (std::size_t index = 0; index < 109; ++index) {
      put32(bytes, 76 + index * 4, FREE);
    }

    put32(bytes, 76, 0);

    for (std::size_t index = 0; index < 128; ++index) {
      put32(bytes, 512 + index * 4, FREE);
    }

    put32(bytes, 512, 0xfffffffd);
    put32(bytes, 516, END);

    for (std::uint32_t sector = 2; sector < 26; ++sector) {
      put32(bytes, 512 + sector * 4, sector == 17 || sector == 25 ? END : sector + 1);
    }

    const auto entry = [&](std::size_t index, std::u16string_view name, std::uint8_t type, std::uint32_t first,
                           std::uint32_t size) {
      const auto offset = 1024 + index * 128;

      for (std::size_t character = 0; character < name.size(); ++character) {
        put16(bytes, offset + character * 2, name[character]);
      }

      put16(bytes, offset + 64, static_cast<std::uint16_t>((name.size() + 1) * 2));
      bytes[offset + 66] = type;
      bytes[offset + 67] = 1;
      put32(bytes, offset + 68, FREE);
      put32(bytes, offset + 72, FREE);
      put32(bytes, offset + 76, FREE);
      put32(bytes, offset + 116, first);
      put32(bytes, offset + 120, size);
    };

    entry(0, u"Root Entry", 5, END, 0);
    entry(1, u"WordDocument", 2, 2, 8192);
    entry(2, u"1Table", 2, 18, 4096);
    put32(bytes, 1024 + 76, 1);
    put32(bytes, 1024 + 128 + 68, 2);
    std::copy(word.begin(), word.end(), bytes.begin() + 1536);
    std::copy(table.begin(), table.end(), bytes.begin() + 9728);

    return bytes;
  }

  Document load(const Limits &limits = {}) const {
    return reader::formats::loadDoc(container(), limits);
  }
};

std::string plain(const Document &document) {
  std::string result;

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        result += span.text;
      }

      result += '\n';
    }
  }

  return result;
}

void rejects(const std::function<void()> &action, ErrorCode expected = ErrorCode::INVALID_DOCUMENT) {
  try {
    action();
  } catch (const ReaderError &error) {
    check(error.code == expected, error.what());

    return;
  }

  throw std::runtime_error("Expected DOC rejection");
}

void unicodeAndOwnership() {
  Fixture fixture(u"Original Привет 界 \U0001f642\rSecond paragraph\r");

  fixture.pieces({19, fixture.characters}, false);

  auto bytes = fixture.container();
  const auto document = reader::formats::loadDoc(bytes, {});

  bytes.assign(bytes.size(), 0xff);
  bytes.clear();
  bytes.shrink_to_fit();
  check(document.format == BookFormat::DOC, "DOC identity missing");
  check(plain(document) == "Original Привет 界 🙂\nSecond paragraph\n", "UTF-16 piece text or ownership failed");
}

void emptyDocument() {
  Fixture fixture(u"\r\r");

  check(fixture.load().blocks.empty(), "Whitespace-only DOC invented drawing content");
}

void compressedUnicode() {
  Fixture fixture(u"xxxxxxxxx\r");
  constexpr std::array<std::uint8_t, 10> TEXT = {'A', 0x80, 0x8e, 0x82, 0x9f, 0x8d, 0xe9, 0x91, 'Z', '\r'};

  std::copy(TEXT.begin(), TEXT.end(), fixture.word.begin() + TEXT_OFFSET);
  fixture.pieces({4, fixture.characters}, true);

  check(plain(fixture.load()) == "A\xc2\x80\xc2\x8e‚Ÿ\xc2\x8d"
                                 "é‘Z\n",
        "Compressed DOC must use FcCompressed mapping, not a language code page");
}

void declaredSymbols() {
  Fixture fixture(u"(\r");

  fixture.formatting(false, {0x09, 0x6a, 0, 0, 0xd6, 0xf0});

  check(plain(fixture.load()) == "\xef\x83\x96\n", "Declared DOC symbol lost its Unicode code point");

  Fixture surrogate(u"(\r");

  surrogate.formatting(false, {0x09, 0x6a, 0, 0, 0, 0xd8});
  rejects([&] {
    surrogate.load();
  });
}

void directFormatting() {
  Fixture fixture(u"Styled paragraph\r");

  fixture.formatting(false, {0x35, 0x08, 1, 0x36, 0x08, 1, 0x3e, 0x2a, 1});
  fixture.formatting(true,
                     {0x61, 0x24, 1, 0x5e, 0x84, 0xd0, 2, 0x5d, 0x84, 0x68, 1, 0x60, 0x84, 0xe0, 1, 0x40, 0x26, 1});

  const auto document = fixture.load();
  const auto &paragraph = std::get<Paragraph>(document.blocks.at(0));
  const auto &span = paragraph.spans.at(0);

  check(span.bold && span.italic && span.underline, "FKP character formatting missing");
  check(paragraph.heading == 2 && paragraph.alignment == Alignment::CENTER, "FKP paragraph presentation missing");
  check(paragraph.geometry.leftInset > paragraph.geometry.rightInset && paragraph.geometry.firstLineIndent > 0,
        "DOC paragraph geometry missing or reversed");
  check(document.contents.size() == 1, "DOC headings must populate contents");
}

void emptyCharacterFormattingRun() {
  Fixture fixture(u"Formatted text\r");

  fixture.formatting(false, {0x35, 0x08, 1});

  constexpr std::size_t PAGE = 8 * 512;

  fixture.word[PAGE + 511] = 2;
  put32(fixture.word, PAGE, TEXT_OFFSET);
  put32(fixture.word, PAGE + 4, TEXT_OFFSET);
  put32(fixture.word, PAGE + 8, TEXT_OFFSET + fixture.characters * 2);
  fixture.word[PAGE + 12] = 255;
  fixture.word[PAGE + 13] = 100;

  const auto document = fixture.load();

  check(plain(document) == "Formatted text\n" && std::get<Paragraph>(document.blocks.at(0)).spans.at(0).bold,
        "Empty character format interval must not hide text or later formatting");
  put32(fixture.word, PAGE + 4, TEXT_OFFSET - 1);
  rejects([&] {
    fixture.load();
  });
}

void fieldsAndBookmarks() {
  Fixture fixture(u"Destination\r\x13 HYPERLINK \\l \"target\" \x14 Jump here\x15\r");
  Bytes names;

  add16(names, 0xffff);
  add16(names, 1);
  add16(names, 0);
  add16(names, 6);

  for (const auto value : std::u16string_view(u"target")) {
    add16(names, value);
  }

  fixture.part(21, names);

  Bytes starts;

  add32(starts, 0);
  add32(starts, fixture.characters);
  add16(starts, 0);
  add16(starts, 0);
  fixture.part(22, starts);

  const auto document = fixture.load();
  const auto &paragraph = std::get<Paragraph>(document.blocks.at(1));

  check(plain(document) == "Destination\nJump here\n", "DOC field instructions leaked into text");
  check(paragraph.spans.at(0).link == "doc#target", "Internal DOC hyperlink unresolved");
  check(document.anchors.at("doc#target") == 0, "DOC bookmark anchor position wrong");
}

void linkedNotesAndTextboxes() {
  Fixture fixture(u"Reference \x02\rNote text\rTextbox text\r");
  constexpr std::uint32_t MAIN_LENGTH = 12;
  constexpr std::uint32_t NOTE_LENGTH = 10;

  put32(fixture.word, 76, MAIN_LENGTH);
  put32(fixture.word, 80, NOTE_LENGTH);
  put32(fixture.word, 100, fixture.characters - MAIN_LENGTH - NOTE_LENGTH);

  Bytes refs;

  add32(refs, 10);
  add32(refs, MAIN_LENGTH);
  add16(refs, 1);
  fixture.part(2, refs);

  Bytes positions;

  add32(positions, 0);
  add32(positions, NOTE_LENGTH);
  fixture.part(3, positions);

  const auto document = fixture.load();

  check(plain(document) == "Reference [1]\n[return] Note text\nTextbox text\n", "DOC note or textbox stories missing");
  check(document.anchors.contains("doc#footnote-1") && document.anchors.contains("doc#footnote-1-ref"),
        "DOC note/backlink anchors missing");

  Fixture breaks(u"Line one\x0bLine two\r");

  check(plain(breaks.load()) == "Line one\nLine two\n", "DOC authored hard line break lost");

  Fixture nested(u"\x13 UNKNOWN \x13 REF target\x14"
                 u"SECRET\x15\x14Visible\x15\r");

  check(plain(nested.load()) == "Visible\n", "Nested DOC field instruction leaked into visible text");
}

void emptyParagraphStyleProperties() {
  Fixture fixture;
  Bytes sheet;

  add16(sheet, 4);
  add16(sheet, 1);
  add16(sheet, 18);

  Bytes record(18);

  put16(record, 0, 0);
  put16(record, 2, 0xfff1);
  put16(record, 4, 2);
  add16(record, 6);

  for (const auto character : std::u16string_view(u"Normal")) {
    add16(record, character);
  }

  add16(record, 0);
  add16(record, 0);
  add16(record, 0);
  put16(record, 6, static_cast<std::uint16_t>(record.size()));
  add16(sheet, static_cast<std::uint16_t>(record.size()));
  sheet.insert(sheet.end(), record.begin(), record.end());
  fixture.part(1, sheet);

  check(plain(fixture.load()) == "Original DOC\n", "Empty style paragraph differences rejected or lost text");

  // A nonempty one-byte PAPX still cannot contain its required two-byte style index.
  put16(sheet, 6 + 2 + 34, 1);

  Fixture truncated;

  truncated.part(1, sheet);
  rejects([&] {
    truncated.load();
  });
}

void styleCycle() {
  Fixture fixture;
  Bytes sheet;

  add16(sheet, 4);
  add16(sheet, 2);
  add16(sheet, 10);

  for (std::uint16_t index = 0; index < 2; ++index) {
    add16(sheet, 14);
    add16(sheet, 0xffe);
    add16(sheet, static_cast<std::uint16_t>(((1 - index) << 4) | 1));
    add16(sheet, 0);
    add16(sheet, 14);
    add16(sheet, 0);
    add16(sheet, 0);
    add16(sheet, 0);
  }

  fixture.part(1, sheet);
  rejects([&] {
    fixture.load();
  });
}

void rejectionAndLimits() {
  Fixture fixture;

  put16(fixture.word, 10, 0x304);
  rejects(
    [&] {
      fixture.load();
    },
    ErrorCode::UNSUPPORTED_DRM);
  put16(fixture.word, 10, 0x8204);
  rejects(
    [&] {
      fixture.load();
    },
    ErrorCode::UNSUPPORTED_DRM);
  put16(fixture.word, 10, 0x204);
  put16(fixture.word, 2, 0x65);
  rejects(
    [&] {
      fixture.load();
    },
    ErrorCode::UNSUPPORTED_FORMAT);
  put16(fixture.word, 2, 0xc1);
  put32(fixture.table, 13, 0x7ffffff0);
  rejects([&] {
    fixture.load();
  });

  Fixture valid;
  Limits limits;

  limits.maxDocWorkEvents = 0;
  rejects(
    [&] {
      valid.load(limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxExpandedBytes = 8192;
  rejects(
    [&] {
      valid.load(limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxTextParagraphBytes = 3;
  rejects(
    [&] {
      valid.load(limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxBlocks = 0;
  rejects(
    [&] {
      valid.load(limits);
    },
    ErrorCode::LIMIT_EXCEEDED);

  Fixture shortFont;
  Bytes fonts;

  add16(fonts, 1);
  add16(fonts, 0);
  fonts.push_back(1);
  fonts.push_back(0);
  shortFont.part(15, fonts);
  rejects([&] {
    shortFont.load();
  });

  Fixture surrogate(u"\xd800\r");

  rejects([&] {
    surrogate.load();
  });
}

void fieldWorkAdmission() {
  std::u16string source = u"\x13 REF ";

  source.append(39, u'a');
  source += u"\x14";
  source.append(2000, u'x');
  source += u"\x15\r";

  Fixture fixture(source);
  Limits limits;

  limits.maxDocWorkEvents = 10000;
  rejects(
    [&] {
      fixture.load(limits);
    },
    ErrorCode::LIMIT_EXCEEDED);

  Fixture repeated(u"\x13 UNKNOWN value\x14\x14Visible\x15\r");

  rejects([&] {
    repeated.load();
  });
}

void boundedMutations() {
  Fixture fixture(u"Mutation safety original text\rSecond paragraph\r");

  fixture.formatting(false, {0x35, 0x08, 1});
  fixture.formatting(true, {0x61, 0x24, 1});

  const auto original = fixture.container();
  std::uint32_t state = 0x5a17c3U;
  Limits limits;

  limits.maxDocWorkEvents = 20000;
  limits.maxExpandedBytes = 256 * 1024;

  for (unsigned iteration = 0; iteration < 700; ++iteration) {
    auto bytes = original;

    for (unsigned mutation = 0; mutation < 3; ++mutation) {
      state = state * 1664525U + 1013904223U;

      const auto offset = 1536 + state % (bytes.size() - 1536);

      state = state * 1664525U + 1013904223U;
      bytes[offset] ^= static_cast<std::uint8_t>(state >> 24);
    }

    try {
      const auto document = reader::formats::loadDoc(bytes, limits);

      check(document.format == BookFormat::DOC, "Mutated DOC published a different format");
    } catch (const ReaderError &) {
      // Structural failure and exhausted explicit budgets are both valid outcomes.
    }
  }
}

void genuineFixture(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  const Bytes bytes((std::istreambuf_iterator<char>(input)), {});
  const auto document = reader::formats::loadDoc(bytes, {});
  const auto value = plain(document);

  check(value.find("Привет, мир!") != std::string::npos && value.find("🙂") != std::string::npos,
        "Genuine DOC Unicode text missing");
  check(document.resources.size() == 2 && document.contents.size() >= 3, "Genuine DOC images or headings missing");
  check(value.find("Original footnote text") != std::string::npos &&
          value.find("Original endnote text") != std::string::npos,
        "Genuine DOC notes missing");
  check(value.find("Table A1") != std::string::npos && value.find("Table B2") != std::string::npos,
        "Genuine DOC table fallback lost text");

  bool inherited{};
  bool hyperlink{};
  bool noteReturn{};
  bool code{};

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        inherited |= span.text.find("Centered inherited") != std::string::npos && span.bold && span.italic &&
                     span.underline && paragraph->alignment == Alignment::CENTER && paragraph->geometry.leftInset > 0;
        code |= span.code && span.text.find("for number in range") != std::string::npos && paragraph->codeGroup != 0 &&
                !paragraph->codeCandidate;
        hyperlink |= span.link == "doc#destination";
        noteReturn |= span.link == "doc#footnote-1-ref";
      }
    }
  }

  check(code, "Genuine DOC explicit monospace author evidence missing");
  check(inherited && hyperlink && noteReturn, "Genuine DOC styles or navigation missing");
}
} // namespace

int main(int argc, char **argv) {
  try {
    unicodeAndOwnership();
    emptyDocument();
    compressedUnicode();
    declaredSymbols();
    directFormatting();
    emptyCharacterFormattingRun();
    fieldsAndBookmarks();
    linkedNotesAndTextboxes();
    emptyParagraphStyleProperties();
    styleCycle();
    rejectionAndLimits();
    fieldWorkAdmission();
    boundedMutations();

    if (argc > 1) {
      genuineFixture(argv[1]);
    }

    std::cout << "DOC tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
