// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "doc/compound_file.hpp"
#include "internal.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <set>

namespace reader::formats {
namespace {
using Data = std::span<const std::uint8_t>;
constexpr std::size_t FKP_BYTES = 512;
constexpr std::size_t MAX_STYLE_DEPTH = 256;
constexpr std::size_t MAX_FIELD_DEPTH = 64;
constexpr double NOMINAL_TEXT_TWIPS = 9360.0;
constexpr double NOMINAL_LINE_TWIPS = 240.0;

[[noreturn]] void invalidDoc(std::string_view message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, "DOC: " + std::string(message));
}

Data slice(Data bytes, std::size_t offset, std::size_t count) {
  if (offset > bytes.size() || count > bytes.size() - offset) {
    invalidDoc("truncated structure or out-of-range stream offset");
  }

  return bytes.subspan(offset, count);
}

std::uint8_t byteAt(Data bytes, std::size_t offset) {
  return slice(bytes, offset, 1)[0];
}

std::uint16_t wordAt(Data bytes, std::size_t offset) {
  const auto value = slice(bytes, offset, 2);

  return static_cast<std::uint16_t>(value[0] | (static_cast<unsigned>(value[1]) << 8));
}

std::uint32_t longAt(Data bytes, std::size_t offset) {
  const auto value = slice(bytes, offset, 4);

  return static_cast<std::uint32_t>(value[0]) | (static_cast<std::uint32_t>(value[1]) << 8) |
         (static_cast<std::uint32_t>(value[2]) << 16) | (static_cast<std::uint32_t>(value[3]) << 24);
}

struct Budget {
  const Limits &limits;
  std::size_t work{};
  std::size_t expanded{};

  void visit(std::size_t count = 1) {
    if (count > limits.maxDocWorkEvents - work) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DOC parser work exceeds the configured limit");
    }

    work += count;
  }

  void visitProduct(std::size_t bytes, std::size_t repetitions) {
    if (bytes != 0 && repetitions > (limits.maxDocWorkEvents - work) / bytes) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DOC parser work exceeds the configured limit");
    }

    work += bytes * repetitions;
  }

  void reserve(std::size_t count) {
    if (count > limits.maxExpandedBytes - expanded) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DOC expanded content exceeds the configured limit");
    }

    expanded += count;
  }
};

std::string utf8(std::uint32_t value) {
  std::string result;

  if (value <= 0x7f) {
    result += static_cast<char>(value);
  } else if (value <= 0x7ff) {
    result += static_cast<char>(0xc0 | (value >> 6));
    result += static_cast<char>(0x80 | (value & 0x3f));
  } else if (value <= 0xffff) {
    result += static_cast<char>(0xe0 | (value >> 12));
    result += static_cast<char>(0x80 | ((value >> 6) & 0x3f));
    result += static_cast<char>(0x80 | (value & 0x3f));
  } else {
    result += static_cast<char>(0xf0 | (value >> 18));
    result += static_cast<char>(0x80 | ((value >> 12) & 0x3f));
    result += static_cast<char>(0x80 | ((value >> 6) & 0x3f));
    result += static_cast<char>(0x80 | (value & 0x3f));
  }

  return result;
}

std::string unicodeString(Data bytes, Budget &budget) {
  std::string result;

  for (std::size_t pos = 0; pos < bytes.size(); pos += 2) {
    budget.visit();

    std::uint32_t value = wordAt(bytes, pos);

    if (value >= 0xd800 && value <= 0xdbff) {
      const auto low = wordAt(bytes, pos + 2);

      if (low < 0xdc00 || low > 0xdfff) {
        invalidDoc("unpaired UTF-16 high surrogate");
      }

      value = 0x10000 + ((value - 0xd800) << 10) + low - 0xdc00;
      pos += 2;
    } else if (value >= 0xdc00 && value <= 0xdfff) {
      invalidDoc("unpaired UTF-16 low surrogate");
    }

    const auto encoded = utf8(value);

    budget.reserve(encoded.size());
    result += encoded;
  }

  return result;
}

struct Piece {
  std::uint32_t begin{};
  std::uint32_t end{};
  std::uint32_t offset{};
  std::uint16_t prm{};
  bool compressed{};
};

struct Properties {
  bool bold{};
  bool italic{};
  bool underline{};
  bool hidden{};
  bool code{};
  bool binary{};
  bool object{};
  std::optional<std::uint32_t> picture;
  std::optional<std::uint16_t> characterStyle;
  std::optional<std::uint16_t> font;
  std::optional<std::uint16_t> symbol;
  std::optional<Alignment> alignment;
  unsigned heading{};
  ParagraphGeometry geometry;
  ParagraphGeometryPresence authoredGeometry;
};

struct Style {
  std::uint16_t parent{0xfff};
  std::uint16_t builtin{0xffe};
  unsigned kind{};
  bool present{};
  unsigned state{};
  Data paragraph;
  Data character;
  Properties effective;
};

struct FormatRun {
  std::uint32_t begin{};
  std::uint32_t end{};
  std::uint16_t style{};
  Data properties;
};

struct Note {
  std::uint32_t reference{};
  std::uint32_t begin{};
  std::uint32_t end{};
  std::string target;
  std::string back;
};

struct Field {
  std::string instruction;
  std::string link;
  bool result{};
};

bool toggle(std::uint8_t value, bool inherited) {
  if (value == 0x80) {
    return inherited;
  }

  if (value == 0x81) {
    return !inherited;
  }

  if (value > 1) {
    invalidDoc("invalid toggle operand");
  }

  return value != 0;
}

class WordReader {
public:
  WordReader(const Bytes &bytes, const Limits &limits)
      : limits(limits), budget{limits},
        compound(bytes, {limits.maxFileBytes, limits.maxDocDirectoryEntries, limits.maxExpandedBytes,
                         limits.maxExpandedBytes, limits.maxDocWorkEvents}),
        writer(document, limits, limits.maxTextParagraphBytes) {
  }

  Document read() {
    if (!compound.hasStream(u"WordDocument")) {
      throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "Compound file does not contain a Word document");
    }

    word = stream(u"WordDocument");
    readFib();
    table = stream(tableName);
    readPieces();
    readFonts();
    readStyles();
    characterRuns = readFormatting(12, false);
    paragraphRuns = readFormatting(13, true);
    readBookmarks();
    readNotes(2, 3, counts[3], counts[4], "footnote");

    const std::uint64_t endnoteBase = static_cast<std::uint64_t>(counts[3]) + counts[4] + counts[5] + counts[7];

    if (endnoteBase > std::numeric_limits<std::uint32_t>::max()) {
      invalidDoc("subdocument positions overflow");
    }

    readNotes(46, 47, static_cast<std::uint32_t>(endnoteBase), counts[8], "endnote");
    render(0, counts[3]);

    for (const auto &note : notes) {
      writer.anchor(note.target);
      writer.paragraph(0, {});

      Span backlink;

      backlink.link = note.back;
      backlink.underline = true;
      text("[return] ", backlink);
      render(note.begin, note.end);
    }

    // [MS-DOC] 2.3.6: textbox text follows the endnote story. Reflow appends it in story order.
    const auto textboxStart = endnoteBase + counts[8];
    const auto textboxEnd = textboxStart + counts[9];

    if (textboxEnd > pieces.back().end) {
      invalidDoc("textbox story outside piece table");
    }

    if (counts[9] != 0) {
      render(static_cast<std::uint32_t>(textboxStart), static_cast<std::uint32_t>(textboxEnd));
    }

    writer.flush();

    resolveBookLinks(document);
    retainResolvedContents(document);
    document.format = BookFormat::DOC;

    return std::move(document);
  }

private:
  Bytes stream(std::u16string_view name) {
    auto result = compound.readStream(name);

    budget.reserve(result.size());

    return result;
  }

  Data tablePart(std::size_t index) const {
    const auto offset = longAt(word, pairsOffset + index * 8);
    const auto length = longAt(word, pairsOffset + index * 8 + 4);

    return length == 0 ? Data{} : slice(table, offset, length);
  }

  void readFib() {
    // [MS-DOC] 2.5.1 Fib, 2.5.2 FibBase, 2.5.15 How to read the FIB.
    if (wordAt(word, 0) != 0xa5ec) {
      invalidDoc("invalid Word FIB identifier");
    }

    const auto flags = wordAt(word, 10);

    if ((flags & 0x8100) != 0) {
      throw ReaderError(ErrorCode::UNSUPPORTED_DRM, "Encrypted or obfuscated legacy Word documents are unsupported");
    }

    const auto version = wordAt(word, 2);

    if (version != 0xc1 && version != 0xd9 && version != 0x101 && version != 0x10c && version != 0x112) {
      throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "Only Word 97-2003 binary DOC dialects are supported");
    }

    tableName = (flags & 0x200) != 0 ? u"1Table" : u"0Table";

    std::size_t pos = 32;
    const auto shortCount = wordAt(word, pos);

    pos += 2;
    slice(word, pos, static_cast<std::size_t>(shortCount) * 2);
    pos += static_cast<std::size_t>(shortCount) * 2;

    const auto longCount = wordAt(word, pos);

    pos += 2;

    if (longCount < 11) {
      invalidDoc("FIB lacks subdocument counts");
    }

    slice(word, pos, static_cast<std::size_t>(longCount) * 4);

    for (std::size_t index = 0; index < counts.size(); ++index) {
      counts[index] = longAt(word, pos + index * 4);

      if (index >= 3 && counts[index] > 0x7fffffffU) {
        invalidDoc("negative subdocument length");
      }
    }

    pos += static_cast<std::size_t>(longCount) * 4;

    const auto pairCount = wordAt(word, pos);

    pairsOffset = pos + 2;

    if (pairCount < 93) {
      invalidDoc("truncated Word 97 FIB offset table");
    }

    slice(word, pairsOffset, static_cast<std::size_t>(pairCount) * 8);

    const auto meaningful = counts[0];

    if (meaningful > word.size()) {
      invalidDoc("WordDocument meaningful size exceeds stream size");
    }

    if (meaningful != 0) {
      word.resize(meaningful);
    }
  }

  void readPieces() {
    // [MS-DOC] 2.4.1 Retrieving Text; 2.9.38 Clx; 2.9.73 FcCompressed; 2.8.35 PlcPcd.
    const auto clx = tablePart(33);
    std::size_t pos{};

    while (pos < clx.size() && byteAt(clx, pos) == 1) {
      budget.visit();

      const auto count = wordAt(clx, pos + 1);

      budget.reserve(sizeof(Data));
      pieceProperties.push_back(slice(clx, pos + 3, count));
      pos += 3 + count;
    }

    if (byteAt(clx, pos) != 2) {
      invalidDoc("CLX has no piece table");
    }

    const auto length = longAt(clx, pos + 1);
    const auto plc = slice(clx, pos + 5, length);

    if (plc.size() < 4 || (plc.size() - 4) % 12 != 0) {
      invalidDoc("invalid piece-table length");
    }

    const auto count = (plc.size() - 4) / 12;

    budget.reserve(count * sizeof(Piece));
    pieces.reserve(count);

    for (std::size_t index = 0; index < count; ++index) {
      budget.visit();

      const auto start = longAt(plc, index * 4);
      const auto end = longAt(plc, (index + 1) * 4);
      const auto descriptor = 4 * (count + 1) + index * 8;
      const auto encodedOffset = longAt(plc, descriptor + 2);
      const bool compressed = (encodedOffset & 0x40000000U) != 0;
      const auto offset = (encodedOffset & 0x3fffffffU) / (compressed ? 2 : 1);
      const auto prm = wordAt(plc, descriptor + 6);

      if (start > end || end > 0x7fffffffU || (index == 0 && start != 0)) {
        invalidDoc("invalid piece character positions");
      }

      slice(word, offset, static_cast<std::size_t>(end - start) * (compressed ? 1 : 2));

      if ((prm & 1) != 0 && (prm >> 1) >= pieceProperties.size()) {
        invalidDoc("piece refers to a missing property group");
      }

      pieces.push_back({start, end, offset, prm, compressed});
    }

    if (pieces.empty() || pieces.back().end < counts[3]) {
      invalidDoc("piece table does not cover the main document");
    }
  }

  const Piece &pieceAt(std::uint32_t cp) {
    const auto found = std::upper_bound(pieces.begin(), pieces.end(), cp, [](auto value, const auto &piece) {
      return value < piece.end;
    });

    if (found == pieces.end() || cp < found->begin) {
      invalidDoc("character outside piece table");
    }

    return *found;
  }

  std::uint32_t filePosition(std::uint32_t cp) {
    const auto &piece = pieceAt(cp);

    return piece.offset + (cp - piece.begin) * (piece.compressed ? 1 : 2);
  }

  std::uint16_t characterAt(std::uint32_t cp) {
    // Compressed DOC uses the specified Unicode mapping, not the FIB language's code page.
    constexpr std::array<std::uint16_t, 32> COMPRESSED_HIGH = {
      0x80,   0x81,   0x201a, 0x192,  0x201e, 0x2026, 0x2020, 0x2021, 0x2c6,  0x2030, 0x160,
      0x2039, 0x152,  0x8d,   0x8e,   0x8f,   0x90,   0x2018, 0x2019, 0x201c, 0x201d, 0x2022,
      0x2013, 0x2014, 0x2dc,  0x2122, 0x161,  0x203a, 0x153,  0x9d,   0x9e,   0x178};
    const auto &piece = pieceAt(cp);
    const auto offset = piece.offset + (cp - piece.begin) * (piece.compressed ? 1 : 2);

    if (!piece.compressed) {
      return wordAt(word, offset);
    }

    const auto value = byteAt(word, offset);

    return value >= 0x80 && value < 0xa0 ? COMPRESSED_HIGH[value - 0x80] : value;
  }

  void ensureData() {
    if (!dataRead) {
      dataRead = true;

      if (compound.hasStream(u"Data")) {
        data = stream(u"Data");
      }
    }
  }

  std::vector<FormatRun> readFormatting(std::size_t pair, bool paragraph) {
    // [MS-DOC] PlcBteChpx/PlcBtePapx, 2.9.33 ChpxFkp, 2.9.174-175 PapxFkp/PapxInFkp.
    const auto plc = tablePart(pair);
    std::vector<FormatRun> result;
    std::set<std::uint32_t> pages;

    if (plc.empty()) {
      return result;
    }

    if (plc.size() < 4 || (plc.size() - 4) % 8 != 0) {
      invalidDoc("invalid formatting-page table length");
    }

    const auto count = (plc.size() - 4) / 8;

    for (std::size_t index = 0; index < count; ++index) {
      budget.visit();

      const auto pageNumber = longAt(plc, 4 * (count + 1) + index * 4) & 0x3fffffU;

      if (!pages.insert(pageNumber).second) {
        invalidDoc("duplicate formatting page");
      }

      const auto page = slice(word, static_cast<std::size_t>(pageNumber) * FKP_BYTES, FKP_BYTES);
      const auto runCount = byteAt(page, 511);
      const auto descriptorStart = (static_cast<std::size_t>(runCount) + 1) * 4;
      const auto descriptorBytes = paragraph ? 13U : 1U;

      if (runCount == 0 || runCount > (paragraph ? 29 : 101)) {
        invalidDoc("invalid formatting-page run count");
      }

      slice(page, descriptorStart, runCount * descriptorBytes);
      budget.reserve(static_cast<std::size_t>(runCount) * sizeof(FormatRun));

      for (std::size_t run = 0; run < runCount; ++run) {
        budget.visit();

        FormatRun entry;

        entry.begin = longAt(page, run * 4);
        entry.end = longAt(page, (run + 1) * 4);

        if (entry.begin > entry.end) {
          invalidDoc("decreasing formatting positions");
        }

        // Some Word writers retain empty CHPX intervals; they describe no characters or property data to read.
        if (!paragraph && entry.begin == entry.end) {
          continue;
        }

        if (entry.begin == entry.end) {
          invalidDoc("empty paragraph formatting interval");
        }

        auto offset = static_cast<std::size_t>(byteAt(page, descriptorStart + run * descriptorBytes)) * 2;

        if (offset != 0) {
          std::size_t length = byteAt(page, offset++);

          if (paragraph) {
            if (length == 0) {
              length = static_cast<std::size_t>(byteAt(page, offset++)) * 2;
            } else {
              length = length * 2 - 1;
            }

            const auto group = slice(page.first(511), offset, length);

            entry.style = wordAt(group, 0);
            entry.properties = group.subspan(2);
          } else {
            entry.properties = slice(page.first(511), offset, length);
          }
        }

        result.push_back(entry);
      }
    }

    std::sort(result.begin(), result.end(), [](const auto &left, const auto &right) {
      return left.begin < right.begin;
    });

    for (std::size_t index = 1; index < result.size(); ++index) {
      budget.visit();

      if (result[index - 1].end > result[index].begin) {
        invalidDoc("overlapping formatting runs");
      }
    }

    return result;
  }

  const FormatRun *formatAt(const std::vector<FormatRun> &runs, std::uint32_t offset) {
    const auto found = std::upper_bound(runs.begin(), runs.end(), offset, [](auto value, const auto &run) {
      return value < run.end;
    });

    return found == runs.end() || offset < found->begin ? nullptr : &*found;
  }

  void readFonts() {
    // [MS-DOC] FFN and SttbfFfn: fixed-pitch family is explicit author evidence.
    const auto fonts = tablePart(15);

    if (fonts.empty()) {
      return;
    }

    const auto count = wordAt(fonts, 0);
    std::size_t pos = 4;

    budget.reserve(static_cast<std::size_t>(count) * sizeof(bool));

    for (std::size_t index = 0; index < count; ++index) {
      budget.visit();

      const auto length = static_cast<std::size_t>(byteAt(fonts, pos)) + 1;
      const auto font = slice(fonts, pos, length);

      slice(font, 0, 42);

      const auto nameBytes = font.subspan(40);
      std::size_t nameUnits{};

      while (nameUnits * 2 + 1 < nameBytes.size() && wordAt(nameBytes, nameUnits * 2) != 0) {
        ++nameUnits;
      }

      auto name = unicodeString(nameBytes.first(nameUnits * 2), budget);

      std::transform(name.begin(), name.end(), name.begin(), [](unsigned char value) {
        return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : static_cast<char>(value);
      });
      fixedFonts.push_back((byteAt(font, 1) & 3) == 1 || (byteAt(font, 1) & 0x70) == 0x30 || name == "consolas" ||
                           name == "courier new" || name == "courier" || name == "liberation mono" ||
                           name == "dejavu sans mono" || name == "monospace");
      pos += length;
    }
  }

  void readStyles() {
    // [MS-DOC] 2.9.271 STSH, 2.9.260 StdfBase, LPStd, Xstz and StkParaGRLPUPX.
    const auto sheet = tablePart(1);

    if (sheet.empty()) {
      return;
    }

    const auto headerBytes = wordAt(sheet, 0);
    const auto header = slice(sheet, 2, headerBytes);
    const auto count = wordAt(header, 0);
    const auto baseBytes = wordAt(header, 2);
    std::size_t pos = 2 + headerBytes;

    if (count >= 0xfff || baseBytes < 10) {
      invalidDoc("invalid stylesheet header");
    }

    budget.reserve(static_cast<std::size_t>(count) * sizeof(Style));
    styles.resize(count);

    for (auto &style : styles) {
      budget.visit();

      const auto length = wordAt(sheet, pos);

      pos += 2;

      const auto record = slice(sheet, pos, length);

      pos += length;

      if (length == 0) {
        continue;
      }

      slice(record, 0, baseBytes);
      style.present = true;
      style.builtin = wordAt(record, 0) & 0xfff;
      style.kind = wordAt(record, 2) & 15;
      style.parent = wordAt(record, 2) >> 4;

      const unsigned groupCount = wordAt(record, 4) & 15;
      const auto nameLength = wordAt(record, baseBytes);
      std::size_t groupPos = baseBytes + 2 + static_cast<std::size_t>(nameLength) * 2 + 2;

      slice(record, baseBytes + 2, static_cast<std::size_t>(nameLength) * 2 + 2);

      for (unsigned group = 0; group < groupCount; ++group) {
        budget.visit();
        groupPos += groupPos % 2;

        const auto groupBytes = wordAt(record, groupPos);
        const auto properties = slice(record, groupPos + 2, groupBytes);

        groupPos += 2 + groupBytes;

        if (style.kind == 1 && group == 0 && !properties.empty()) {
          // MS-DOC 2.9.140/2.9.338 allow an empty set of differences from the parent style.
          wordAt(properties, 0);
          style.paragraph = properties.subspan(2);
        } else if ((style.kind == 1 && group == 1) || (style.kind == 2 && group == 0)) {
          style.character = properties;
        }
      }
    }

    for (std::size_t index = 0; index < styles.size(); ++index) {
      if (styles[index].present) {
        resolveStyle(index);
      }
    }
  }

  void resolveStyle(std::size_t index) {
    std::vector<std::size_t> chain;

    while (index != 0xfff) {
      budget.visit();

      if (index >= styles.size() || !styles[index].present) {
        invalidDoc("style refers to an absent parent");
      }

      auto &style = styles[index];

      if (style.state == 2) {
        break;
      }

      if (style.state == 1) {
        invalidDoc("cyclic style inheritance");
      }

      requireSize(chain.size() + 1, MAX_STYLE_DEPTH, "DOC style inheritance");
      style.state = 1;
      chain.push_back(index);
      index = style.parent;
    }

    while (!chain.empty()) {
      const auto current = chain.back();
      auto &style = styles[current];

      chain.pop_back();

      if (style.parent != 0xfff) {
        style.effective = styles[style.parent].effective;
      }

      if (style.builtin >= 1 && style.builtin <= 9) {
        style.effective.heading = style.builtin;
      }

      const auto inherited = style.effective;

      apply(style.effective, style.paragraph, inherited, 1);
      apply(style.effective, style.character, inherited, 2);
      style.state = 2;
    }
  }

  Properties styleProperties(std::uint16_t index) {
    if (styles.empty() || index == 0xfff || index == 0) {
      return !styles.empty() && styles[0].present ? styles[0].effective : Properties{};
    }

    if (index >= styles.size()) {
      invalidDoc("formatting refers to absent style " + std::to_string(index));
    }

    // Fixed-index built-in styles may have empty LPStd records (MS-DOC 2.9.271).
    if (!styles[index].present && index <= 12) {
      return {};
    }

    if (!styles[index].present) {
      invalidDoc("formatting refers to an empty custom style");
    }

    return styles[index].effective;
  }

  void applyOne(Properties &properties, std::uint16_t operation, Data operand, const Properties &inherited) {
    // [MS-DOC] 2.6.1 Character Properties and 2.6.2 Paragraph Properties.
    const auto signedWord = [&] {
      return static_cast<std::int16_t>(wordAt(operand, 0));
    };

    switch (operation) {
    case 0x0835:
      properties.bold = toggle(byteAt(operand, 0), inherited.bold);
      break;
    case 0x0836:
      properties.italic = toggle(byteAt(operand, 0), inherited.italic);
      break;
    case 0x083c:
      properties.hidden = toggle(byteAt(operand, 0), inherited.hidden);
      break;
    case 0x2a3e:
      properties.underline = byteAt(operand, 0) != 0;
      break;
    case 0x4a30:
      properties.characterStyle = wordAt(operand, 0);
      break;
    case 0x4a4f:
    case 0x4a50:
    case 0x4a51:
      properties.font = wordAt(operand, 0);
      properties.code = *properties.font < fixedFonts.size() && fixedFonts[*properties.font];
      break;
    case 0x6a09:
      // [MS-DOC] 2.9.47 CSymbolOperand: retain the declared code point without inventing a font glyph mapping.
      properties.symbol = wordAt(operand, 2);
      break;
    case 0x6a03:
      properties.picture = longAt(operand, 0);
      break;
    case 0x0806:
      properties.binary = byteAt(operand, 0) != 0;
      break;
    case 0x080a:
    case 0x0856:
      properties.object = byteAt(operand, 0) != 0;
      break;
    case 0x2403:
    case 0x2461: {
      const auto value = byteAt(operand, 0);

      if (value <= 3) {
        constexpr std::array<Alignment, 4> ALIGNMENTS = {Alignment::LEFT, Alignment::CENTER, Alignment::RIGHT,
                                                         Alignment::JUSTIFY};

        properties.alignment = ALIGNMENTS[value];
      }

      break;
    }
    case 0x840f:
    case 0x845e:
      properties.geometry.leftInset = signedWord() / NOMINAL_TEXT_TWIPS;
      properties.authoredGeometry.leftInset = true;
      break;
    case 0x840e:
    case 0x845d:
      properties.geometry.rightInset = signedWord() / NOMINAL_TEXT_TWIPS;
      properties.authoredGeometry.rightInset = true;
      break;
    case 0x8411:
    case 0x8460:
      properties.geometry.firstLineIndent = signedWord() / NOMINAL_TEXT_TWIPS;
      properties.authoredGeometry.firstLineIndent = true;
      break;
    case 0xa413:
      properties.geometry.spaceBefore = wordAt(operand, 0) / NOMINAL_LINE_TWIPS;
      properties.authoredGeometry.spaceBefore = true;
      break;
    case 0xa414:
      properties.geometry.spaceAfter = wordAt(operand, 0) / NOMINAL_LINE_TWIPS;
      properties.authoredGeometry.spaceAfter = true;
      break;
    case 0x2640:
      properties.heading = byteAt(operand, 0) <= 8 ? byteAt(operand, 0) + 1 : 0;
      break;
    default:
      break;
    }
  }

  void apply(Properties &properties, Data group, const Properties &inherited, unsigned category, unsigned depth = 0) {
    // [MS-DOC] 2.2.5.1 Sprm: operand sizes permit safely skipping unsupported presentation properties.
    requireSize(depth, MAX_STYLE_DEPTH, "DOC property indirection");

    std::size_t pos{};

    while (pos < group.size()) {
      budget.visit();

      if (group.size() - pos == 1 && group[pos] == 0) {
        break;
      }

      const auto operation = wordAt(group, pos);
      const auto encoding = operation >> 13;
      constexpr std::array<std::size_t, 8> OPERAND_BYTES = {1, 1, 2, 4, 2, 2, 0, 3};
      std::size_t size = OPERAND_BYTES[encoding];
      std::size_t operandPos = pos + 2;

      if (encoding == 6) {
        if (operation == 0xd608) {
          const auto count = wordAt(group, operandPos);

          if (count == 0) {
            invalidDoc("invalid table definition size");
          }

          size = count - 1;
          operandPos += 2;
        } else if (operation == 0xc615 && byteAt(group, operandPos) == 255) {
          const auto deleted = byteAt(group, operandPos + 1);
          const auto added = byteAt(group, operandPos + 2 + static_cast<std::size_t>(deleted) * 4);

          size = 2 + static_cast<std::size_t>(deleted) * 4 + static_cast<std::size_t>(added) * 3;
          ++operandPos;
        } else {
          size = byteAt(group, operandPos++);
        }
      }

      const auto operand = slice(group, operandPos, size);

      pos = operandPos + size;

      if ((static_cast<unsigned>(operation >> 10) & 7U) != category) {
        continue;
      }

      if (operation == 0x6645 || operation == 0x6646) {
        ensureData();

        const auto offset = longAt(operand, 0);
        const auto length = wordAt(data, offset);

        apply(properties, slice(data, static_cast<std::size_t>(offset) + 2, length), inherited, category, depth + 1);
      } else {
        applyOne(properties, operation, operand, inherited);
      }
    }
  }

  void applyPiece(Properties &properties, std::uint32_t cp, const Properties &inherited, unsigned category) {
    const auto prm = pieceAt(cp).prm;

    if ((prm & 1) != 0) {
      apply(properties, pieceProperties[prm >> 1], inherited, category);

      return;
    }

    // [MS-DOC] 2.9.215 Prm0, only reader-visible properties need materialization.
    const auto index = (prm >> 1) & 0x7f;
    const std::array<std::uint8_t, 1> operand = {static_cast<std::uint8_t>(prm >> 8)};
    std::uint16_t operation{};

    switch (index) {
    case 0x05:
      operation = 0x2461;
      break;
    case 0x55:
      operation = 0x0835;
      break;
    case 0x56:
      operation = 0x0836;
      break;
    case 0x5c:
      operation = 0x083c;
      break;
    case 0x5e:
      operation = 0x2a3e;
      break;
    case 0x78:
      operation = 0x2640;
      break;
    default:
      break;
    }

    if ((static_cast<unsigned>(operation >> 10) & 7U) == category) {
      budget.visit();
      applyOne(properties, operation, operand, inherited);
    }
  }

  void readBookmarks() {
    // [MS-DOC] SttbfBkmk (2.9.279), PlcfBkf; names and starts are parallel arrays.
    const auto names = tablePart(21);
    const auto starts = tablePart(22);

    if (names.empty() && starts.empty()) {
      return;
    }

    if (wordAt(names, 0) != 0xffff || wordAt(names, 4) != 0 || starts.size() < 4 || (starts.size() - 4) % 8 != 0) {
      invalidDoc("invalid bookmark tables");
    }

    const auto count = wordAt(names, 2);

    if (count != (starts.size() - 4) / 8) {
      invalidDoc("bookmark name/start counts differ");
    }

    std::size_t pos = 6;

    for (std::size_t index = 0; index < count; ++index) {
      budget.visit();

      const auto length = wordAt(names, pos);
      const auto cp = longAt(starts, index * 4);

      pos += 2;

      auto name = unicodeString(slice(names, pos, static_cast<std::size_t>(length) * 2), budget);

      pos += static_cast<std::size_t>(length) * 2;

      if (cp > counts[3]) {
        invalidDoc("bookmark outside main document");
      }

      bookmarks.emplace(cp, "doc#" + name);
    }
  }

  void readNotes(std::size_t refPair, std::size_t textPair, std::uint32_t base, std::uint32_t length,
                 std::string_view kind) {
    // [MS-DOC] 2.3.2/2.3.5 Footnotes/Endnotes, PlcffndRef and PlcffndTxt.
    const auto refs = tablePart(refPair);
    const auto positions = tablePart(textPair);

    if (refs.empty()) {
      return;
    }

    if (refs.size() < 4 || (refs.size() - 4) % 6 != 0) {
      invalidDoc("invalid note reference table");
    }

    const auto count = (refs.size() - 4) / 6;

    slice(positions, 0, (count + 1) * 4);
    budget.reserve(count * sizeof(Note));

    for (std::size_t index = 0; index < count; ++index) {
      budget.visit();

      const auto reference = longAt(refs, index * 4);
      const auto start = longAt(positions, index * 4);
      const auto end = longAt(positions, (index + 1) * 4);
      const auto target = "doc#" + std::string(kind) + "-" + std::to_string(index + 1);

      if (reference >= counts[3] || start > end || end > length ||
          static_cast<std::uint64_t>(base) + end > pieces.back().end) {
        invalidDoc("note outside its subdocument");
      }

      notes.push_back({reference, base + start, base + end, target, target + "-ref"});
    }

    std::sort(notes.begin(), notes.end(), [](const auto &left, const auto &right) {
      return left.reference < right.reference;
    });
  }

  std::string fieldLink(std::string_view instruction) {
    // Charge both the linear grammar scan and token copies before touching the instruction.
    budget.visitProduct(instruction.size(), 2);

    std::vector<std::string> tokens;
    std::size_t pos{};

    while (pos < instruction.size()) {
      budget.visit();

      while (pos < instruction.size() && instruction[pos] == ' ') {
        ++pos;
      }

      if (pos == instruction.size()) {
        break;
      }

      const bool quoted = instruction[pos] == '"';
      const auto start = pos + (quoted ? 1 : 0);

      pos = start;

      while (pos < instruction.size() && instruction[pos] != (quoted ? '"' : ' ')) {
        ++pos;
      }

      budget.reserve(sizeof(std::string) + pos - start);
      tokens.emplace_back(instruction.substr(start, pos - start));
      pos += pos < instruction.size() ? 1 : 0;
    }

    if (tokens.empty()) {
      return {};
    }

    const auto makeLink = [&](std::string_view target) {
      budget.visitProduct(target.size(), 2);
      budget.reserve(target.size() + 4);

      return "doc#" + std::string(target);
    };

    if (tokens[0] == "REF" || tokens[0] == "PAGEREF" || tokens[0] == "NOTEREF") {
      return tokens.size() > 1 ? makeLink(tokens[1]) : std::string{};
    }

    if (tokens[0] == "HYPERLINK") {
      for (std::size_t index = 1; index + 1 < tokens.size(); ++index) {
        if (tokens[index] == "\\l") {
          return makeLink(tokens[index + 1]);
        }
      }
    }

    return {};
  }

  void text(std::string_view value, const Span &style) {
    // BlockWriter compares an existing link for each UTF-8 byte and may copy it into a new span.
    budget.visitProduct(style.link.size(), value.size() + 1);
    budget.reserve(value.size());
    writer.text(value, style);
  }

  void image(const Properties &properties) {
    if (!properties.picture || properties.binary || properties.object) {
      text("[embedded object]", {});

      return;
    }

    const auto offset = *properties.picture;
    const auto cached = pictures.find(offset);

    if (cached != pictures.end()) {
      writer.image(cached->second, "[image]");

      return;
    }

    ensureData();

    // [MS-DOC] 2.9.190/192 PICF/PICFAndOfficeArtData; [MS-ODRAW] 2.2.1, 2.2.23, 2.2.27-30.
    const auto length = longAt(data, offset);
    const auto picture = slice(data, offset, length);
    const auto header = wordAt(picture, 4);
    const auto mapping = wordAt(picture, 6);

    if (header < 68) {
      invalidDoc("invalid picture header length");
    }

    std::size_t start = header;

    if (mapping == 0x66) {
      start += static_cast<std::size_t>(byteAt(picture, start)) + 1;
    }

    if (mapping != 0x64 && mapping != 0x66) {
      text("[unsupported image]", {});

      return;
    }

    const auto resource = officeArt(slice(picture, start, picture.size() - start), 0);

    if (resource.empty()) {
      text("[unsupported image]", {});

      return;
    }

    pictures.emplace(offset, resource);
    writer.image(resource, "[image]");
  }

  std::string officeArt(Data records, unsigned depth) {
    requireSize(depth, MAX_FIELD_DEPTH, "DOC drawing nesting");

    std::size_t pos{};

    while (pos < records.size()) {
      budget.visit();

      const auto versionInstance = wordAt(records, pos);
      const auto type = wordAt(records, pos + 2);
      const auto length = longAt(records, pos + 4);
      const auto payload = slice(records, pos + 8, length);

      pos += 8 + length;

      if ((versionInstance & 15) == 15) {
        auto result = officeArt(payload, depth + 1);

        if (!result.empty()) {
          return result;
        }
      } else if (type == 0xf007) {
        // OfficeArtFBSE has a 36-byte fixed header and optional name before an inline BLIP.
        const auto nameBytes = byteAt(payload, 33);
        const auto nested = 36 + static_cast<std::size_t>(nameBytes);

        if (nested < payload.size()) {
          auto result = officeArt(payload.subspan(nested), depth + 1);

          if (!result.empty()) {
            return result;
          }
        }
      } else if (type == 0xf01d || type == 0xf01e || type == 0xf02a) {
        const auto instance = versionInstance >> 4;
        const bool twoUids = instance == 0x6e1 || instance == 0x46b || instance == 0x6e3 || instance == 0x6e5;
        const std::size_t prefix = twoUids ? 33 : 17;

        slice(payload, 0, prefix);

        const auto encoded = payload.subspan(prefix);
        const auto media = type == 0xf01e ? "image/png" : "image/jpeg";

        requireSize(encoded.size(), limits.maxImageBytes, "DOC embedded image");
        budget.reserve(encoded.size());

        const auto key = "doc:image:" + std::to_string(document.resources.size());
        Resource resource;

        resource.mediaType = media;
        resource.bytes.assign(encoded.begin(), encoded.end());
        document.resources.emplace(key, std::move(resource));

        return key;
      }
    }

    return {};
  }

  void setParagraph(const Properties &properties) {
    writer.paragraph(properties.heading, properties.alignment, properties.code, properties.geometry);
    writer.semantics(ParagraphRole::PROSE, properties.authoredGeometry);

    if (properties.code) {
      if (codeGroup == 0) {
        codeGroup = writer.nextCodeGroup();
      }

      writer.codeRegion(codeGroup, false, {});
    } else {
      codeGroup = 0;
    }
  }

  void render(std::uint32_t begin, std::uint32_t end) {
    std::vector<Field> fields;
    std::uint32_t pos = begin;

    while (pos < end) {
      budget.visit();

      const auto paragraphStart = pos;
      auto paragraphEnd = pos;

      while (paragraphEnd < end) {
        budget.visit();

        const auto value = characterAt(paragraphEnd++);

        if (value == 0x0d || value == 0x07) {
          break;
        }
      }

      const auto *paragraphRun = formatAt(paragraphRuns, filePosition(paragraphEnd - 1));
      auto properties = styleProperties(paragraphRun ? paragraphRun->style : 0);
      const auto inherited = properties;

      if (paragraphRun) {
        apply(properties, paragraphRun->properties, inherited, 1);
      }

      applyPiece(properties, paragraphEnd - 1, inherited, 1);
      setParagraph(properties);

      const auto headingTarget = "doc#heading-" + std::to_string(paragraphStart);

      if (properties.heading != 0) {
        writer.anchor(headingTarget);
      }

      std::string heading;
      const FormatRun *lastRun = nullptr;
      const Piece *lastPiece = nullptr;
      Properties characterProperties = properties;
      bool haveCharacterProperties{};

      while (pos < paragraphEnd) {
        budget.visit();

        const auto [first, last] = bookmarks.equal_range(pos);

        for (auto bookmark = first; bookmark != last; ++bookmark) {
          writer.anchor(bookmark->second);
        }

        const auto &piece = pieceAt(pos);
        const auto offset = piece.offset + (pos - piece.begin) * (piece.compressed ? 1 : 2);
        const auto *run = formatAt(characterRuns, offset);

        if (!haveCharacterProperties || run != lastRun || &piece != lastPiece) {
          characterProperties = properties;

          if (run) {
            auto probe = properties;

            apply(probe, run->properties, inherited, 2);

            if (probe.characterStyle) {
              const auto style = styleProperties(*probe.characterStyle);

              characterProperties.bold = style.bold;
              characterProperties.italic = style.italic;
              characterProperties.underline = style.underline;
              characterProperties.code = style.code;
              characterProperties.hidden = style.hidden;
            }

            const auto characterBase = characterProperties;

            apply(characterProperties, run->properties, characterBase, 2);
          }

          const auto characterBase = characterProperties;

          applyPiece(characterProperties, pos, characterBase, 2);
          lastRun = run;
          lastPiece = &piece;
          haveCharacterProperties = true;
        }

        const auto cp = pos;
        std::uint32_t value = characterAt(pos++);

        if (value >= 0xd800 && value <= 0xdbff) {
          if (pos >= paragraphEnd) {
            invalidDoc("unpaired text surrogate");
          }

          const auto low = characterAt(pos++);

          if (low < 0xdc00 || low > 0xdfff) {
            invalidDoc("unpaired text surrogate");
          }

          value = 0x10000 + ((value - 0xd800) << 10) + low - 0xdc00;
        } else if (value >= 0xdc00 && value <= 0xdfff) {
          invalidDoc("unpaired text surrogate");
        }

        if (value == 0x13) {
          requireSize(fields.size() + 1, MAX_FIELD_DEPTH, "DOC field nesting");
          fields.emplace_back();

          continue;
        }

        if (value == 0x14) {
          if (!fields.empty()) {
            if (fields.back().result) {
              invalidDoc("duplicate field separator");
            }

            fields.back().result = true;
            fields.back().link = fieldLink(fields.back().instruction);
          }

          continue;
        }

        if (value == 0x15) {
          if (!fields.empty()) {
            fields.pop_back();
          }

          continue;
        }

        const auto instructionField = std::find_if(fields.rbegin(), fields.rend(), [](const auto &field) {
          return !field.result;
        });

        if (instructionField != fields.rend()) {
          const auto encoded = utf8(value == '\r' ? ' ' : value);

          requireSize(instructionField->instruction.size() + encoded.size(), limits.maxTextParagraphBytes,
                      "DOC field instruction");
          budget.reserve(encoded.size());
          instructionField->instruction += encoded;

          continue;
        }

        if (characterProperties.hidden || value == 0x0d || value == 0x07) {
          continue;
        }

        Span span;

        span.bold = characterProperties.bold;
        span.italic = characterProperties.italic;
        span.underline = characterProperties.underline;
        span.code = characterProperties.code;

        for (const auto &field : fields) {
          if (field.result && !field.link.empty()) {
            budget.visit(field.link.size());
            span.link = field.link;
            span.underline = true;
          }
        }

        if (value == 1) {
          image(characterProperties);
          setParagraph(properties);

          continue;
        }

        if (value == 2) {
          const auto found = std::lower_bound(notes.begin(), notes.end(), cp, [](const auto &note, auto value) {
            return note.reference < value;
          });

          if (found != notes.end() && found->reference == cp) {
            writer.anchor(found->back);
            span.link = found->target;
            span.underline = true;
            text("[" + std::to_string(static_cast<std::size_t>(found - notes.begin()) + 1) + "]", span);
          }

          continue;
        }

        if (value == 8) {
          text("[drawing object]", span);

          continue;
        }

        if (value == 0x1e || value == 0x1f) {
          text(value == 0x1e ? "-" : "\xc2\xad", span);

          continue;
        }

        if (value == 0x0b) {
          writer.flush();
          setParagraph(properties);

          continue;
        }

        if (value == 0x0c) {
          writer.flush();
          setParagraph(properties);

          continue;
        }

        if (value < 0x20 && value != '\t') {
          continue;
        }

        if (value == '(' && characterProperties.symbol) {
          value = *characterProperties.symbol;

          if (value >= 0xd800 && value <= 0xdfff) {
            invalidDoc("symbol operand is not a Unicode scalar");
          }
        }

        const auto encoded = utf8(value);

        text(encoded, span);

        if (properties.heading != 0) {
          budget.reserve(encoded.size());
          heading += encoded;
        }
      }

      if (!heading.empty()) {
        // The anchor identifies this paragraph before the writer publishes it.
        writer.contents(heading, headingTarget, properties.heading - 1);
      }

      writer.flush();
    }

    if (!fields.empty()) {
      invalidDoc("unclosed field at subdocument end");
    }
  }

  const Limits &limits;
  Budget budget;
  doc::CompoundFile compound;
  Document document;
  BlockWriter writer;
  Bytes word;
  Bytes table;
  Bytes data;
  bool dataRead{};
  std::size_t codeGroup{};
  std::u16string_view tableName;
  std::size_t pairsOffset{};
  std::array<std::uint32_t, 11> counts{};
  std::vector<Piece> pieces;
  std::vector<Data> pieceProperties;
  std::vector<bool> fixedFonts;
  std::vector<Style> styles;
  std::vector<FormatRun> characterRuns;
  std::vector<FormatRun> paragraphRuns;
  std::multimap<std::uint32_t, std::string> bookmarks;
  std::vector<Note> notes;
  std::map<std::uint32_t, std::string> pictures;
};
} // namespace

Document loadDoc(const Bytes &bytes, const Limits &limits) {
  WordReader reader(bytes, limits);

  return reader.read();
}
} // namespace reader::formats
