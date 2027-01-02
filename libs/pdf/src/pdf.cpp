// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "syntax.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

namespace reader_pdf {
using namespace detail;

namespace {
void metadataScalar(std::string &out, std::uint32_t scalar, bool &pendingSpace) {
  if (scalar <= 0x20 || (scalar >= 0x7f && scalar <= 0x9f)) {
    pendingSpace = !out.empty();

    return;
  }

  if (pendingSpace) {
    out += ' ';
    pendingSpace = false;
  }

  utf8(out, scalar);
}

std::string titleText(const Value &value, Budget &budget) {
  if (value.kind != Kind::STRING) {
    fail(ErrorCode::INVALID, "PDF Title must be a string");
  }

  const auto &text = value.text;

  // UTF-16BE expands to at most three UTF-8 bytes per two source bytes.
  // The token was already charged at four units per byte, so this product fits.
  budget.allocate(text.size() * 4);

  if (text.starts_with("\xfe\xff")) {
    if (text.size() % 2 != 0) {
      fail(ErrorCode::INVALID, "Truncated UTF-16 PDF Title");
    }

    std::string result;
    bool pendingSpace{};

    for (std::size_t index = 2; index < text.size(); index += 2) {
      auto unit = [&text](std::size_t at) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(text[at])) * 256 +
               static_cast<unsigned char>(text[at + 1]);
      };

      auto code = unit(index);

      if (code == 0) {
        break;
      }

      if (code >= 0xd800 && code <= 0xdbff) {
        if (text.size() - index < 4) {
          fail(ErrorCode::INVALID, "Truncated PDF Title surrogate");
        }

        const auto low = unit(index + 2);

        if (low < 0xdc00 || low > 0xdfff) {
          fail(ErrorCode::INVALID, "Invalid PDF Title surrogate");
        }

        code = 0x10000 + (code - 0xd800) * 1024 + low - 0xdc00;
        index += 2;
      } else if (code >= 0xdc00 && code <= 0xdfff) {
        fail(ErrorCode::INVALID, "Invalid PDF Title surrogate");
      }

      metadataScalar(result, code, pendingSpace);
    }

    return result;
  }

  // PDFDocEncoding agrees with Latin-1 above 0xa0 except for undefined soft
  // hyphen. The 0x80 range contains typographic symbols, not C1 controls.
  constexpr std::array<std::uint32_t, 32> SPECIAL{0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044,
                                                  0x2039, 0x203a, 0x2212, 0x2030, 0x201e, 0x201c, 0x201d, 0x2018,
                                                  0x2019, 0x201a, 0x2122, 0xfb01, 0xfb02, 0x0141, 0x0152, 0x0160,
                                                  0x0178, 0x017d, 0x0131, 0x0142, 0x0153, 0x0161, 0x017e, 0xfffd};
  constexpr std::array<std::uint32_t, 8> DIACRITICS{0x02d8, 0x02c7, 0x02c6, 0x02d9, 0x02dd, 0x02db, 0x02da, 0x02dc};
  std::string result;
  bool pendingSpace{};

  for (const unsigned char ch : text) {
    if (ch == 0) {
      break;
    }

    const auto scalar = ch >= 0x80 && ch <= 0x9f   ? SPECIAL[ch - 0x80]
                        : ch >= 0x18 && ch <= 0x1f ? DIACRITICS[ch - 0x18]
                        : ch == 0xa0               ? 0x20acu
                        : ch == 0x7f || ch == 0xad ? 0xfffdu
                                                   : std::uint32_t(ch);
    metadataScalar(result, scalar, pendingSpace);
  }

  return result;
}
} // namespace

namespace {
struct Parsed {
  Limits limits;
  std::vector<std::uint8_t> bytes;
  std::vector<Page> programs;
  std::vector<Bookmark> bookmarks;
  std::vector<PageInfo> pages;
  std::string title;
};

// Values borrowed by recipes live in stable map nodes. A completed directory
// never changes. Each page request has its own parser and expansion cache.
struct PageDirectory {
  struct Recipe {
    const Value *contents{};
    const Dictionary *local{};
    Box crop;
  };

  std::map<std::size_t, Entry> entries;
  std::map<std::size_t, Object> objects;
  std::map<std::size_t, PackedStream> packedStreams;
  std::vector<std::pair<std::size_t, std::size_t>> ranges;
  std::vector<Recipe> recipes;
};

class Parser {
public:
  Parser(std::vector<std::uint8_t> bytes, Limits limits, std::stop_token stop, const Inflate &inflate)
      : data{limits, std::move(bytes), {}, {}, {}, {}}, budget{limits, stop}, inflate(inflate),
        source(reinterpret_cast<const char *>(data.bytes.data()), data.bytes.size()) {
  }

  Parser(const Parsed &index, const PageDirectory &directory, std::stop_token stop, const Inflate &inflate)
      : data{index.limits, {}, {}, {}, {}, {}}, budget{index.limits, stop}, inflate(inflate),
        source(reinterpret_cast<const char *>(index.bytes.data()), index.bytes.size()), base(&directory) {
  }

  Page compile(std::size_t index) {
    cancelled(budget.stop);

    if (!base || index >= base->recipes.size()) {
      fail(ErrorCode::INVALID, "PDF page index is outside the document");
    }

    const auto &recipe = base->recipes[index];
    const Dictionary empty;
    auto page = compilePage(resources(), recipe.contents, recipe.local ? *recipe.local : empty, recipe.crop, fonts);
    checkRanges();

    return page;
  }

  Parsed run(PageDirectory *directory = nullptr) {
    building = directory;
    const bool versionOne = source.size() >= 9 && source.starts_with("%PDF-1.") && source[7] >= '0' && source[7] <= '7';
    const bool versionTwo = source.size() >= 9 && source.starts_with("%PDF-2.0");

    if ((!versionOne && !versionTwo) || !space(static_cast<unsigned char>(source[8]))) {
      fail(ErrorCode::INVALID, "Missing or invalid PDF header");
    }

    auto tail = source.size();

    while (tail != 0 && space(static_cast<unsigned char>(source[tail - 1]))) {
      --tail;
    }

    if (tail < 5 || source.substr(tail - 5, 5) != "%%EOF") {
      fail(ErrorCode::INVALID, "Missing PDF EOF marker");
    }

    const auto start = source.rfind("startxref", tail - 5);

    if (start == std::string_view::npos) {
      fail(ErrorCode::INVALID, "Missing PDF xref locator");
    }

    Lexer locator(source.substr(0, tail - 5), budget, start + 9);
    xrefOffset = locator.integer();
    locator.skip();

    if (locator.position != tail - 5 || xrefOffset >= start) {
      fail(ErrorCode::INVALID, "Invalid PDF xref locator");
    }

    auto trailer = readIndices(start);
    const auto count = positive(required(trailer.dictionary, "Size"));

    if (count > data.limits.maxObjects || entries.empty() || entries.rbegin()->first >= count || !entries.contains(0) ||
        entries.at(0).active) {
      fail(ErrorCode::INVALID, "Inconsistent PDF xref size");
    }

    // Only reachable objects are materialized. Tagged documents can contain a
    // large structure tree that is irrelevant to fixed-page rendering.
    const auto &root = dictionary(required(trailer.dictionary, "Root"));
    keys(root, {"Type",
                "Pages",
                "Version",
                "Outlines",
                "PageMode",
                "PageLayout",
                "Lang",
                "Metadata",
                "ViewerPreferences",
                "MarkInfo",
                "PageLabels",
                "Names",
                "Extensions",
                "AcroForm",
                "Dests",
                "StructTreeRoot",
                "OpenAction",
                "JT",
                "Collection",
                "PieceInfo",
                "SpiderInfo",
                "FICL:Enfocus",
                "CREO_AlternateDocSize",
                "CREO_ViewAlternatesExist",
                "ITXT",
                "Threads",
                "LastModified"});

    if (!named(required(root, "Type"), "Catalog")) {
      fail(ErrorCode::INVALID, "Missing PDF catalog type");
    }

    if (data.limits.basicStructureOnly) {
      for (const auto key :
           {"PageLabels", "StructTreeRoot", "OpenAction", "JT", "Collection", "PieceInfo", "SpiderInfo", "FICL:Enfocus",
            "CREO_AlternateDocSize", "CREO_ViewAlternatesExist", "ITXT", "Threads", "LastModified"}) {
        if (optional(root, key)) {
          fail(ErrorCode::UNSUPPORTED, "Document metadata requires the extended PDF profile");
        }
      }
    }

    if (const auto *form = optional(root, "AcroForm")) {
      const auto &fields = dictionary(*form);
      if (optional(fields, "XFA")) {
        fail(ErrorCode::UNSUPPORTED, "PDF XFA forms require a compatible engine");
      }

      if (const auto *widgets = optional(fields, "Fields")) {
        const auto &values = resolve(*widgets);
        if (values.kind != Kind::ARRAY || !values.array.empty()) {
          fail(ErrorCode::UNSUPPORTED, "PDF form fields require a compatible engine");
        }
      }
    }

    if (const auto *info = optional(trailer.dictionary, "Info")) {
      const auto &values = dictionary(*info);
      if (const auto *title = optional(values, "Title")) {
        data.title = titleText(resolve(*title), budget);
      }
    }

    Inherited inherited;
    visit(required(root, "Pages"), inherited, {}, 0);

    if (data.pages.empty()) {
      fail(ErrorCode::UNSUPPORTED, "PDF contains no supported pages");
    }

    if (const auto *legacy = optional(root, "Dests")) {
      for (const auto &[name, value] : dictionary(*legacy)) {
        budget.allocate(name.size() + sizeof(Value) + 128);
        destinations.emplace(name, &value);
      }
    }

    if (const auto *names = optional(root, "Names")) {
      if (const auto *tree = optional(dictionary(*names), "Dests")) {
        readDestinations(*tree, 0);
      }
    }

    if (const auto *opening = optional(root, "OpenAction")) {
      const auto &action = resolve(*opening);
      const Value *destination = &action;
      if (action.kind == Kind::DICTIONARY) {
        keys(action.dictionary, {"Type", "S", "D"});
        if (!named(required(action.dictionary, "S"), "GoTo")) {
          fail(ErrorCode::UNSUPPORTED, "Only local PDF opening destinations are supported");
        }

        destination = &required(action.dictionary, "D");
      }

      auto target = &resolve(*destination);
      if (target->kind == Kind::STRING || target->kind == Kind::NAME) {
        const auto namedTarget = destinations.find(target->text);
        if (namedTarget == destinations.end()) {
          fail(ErrorCode::INVALID, "Missing PDF opening destination");
        }

        target = &resolve(*namedTarget->second);
      }

      if (target->kind == Kind::DICTIONARY) {
        target = &resolve(required(target->dictionary, "D"));
      }

      if (target->kind != Kind::ARRAY || target->array.empty() || target->array.front().kind != Kind::REFERENCE ||
          !pageNumbers.contains(target->array.front().ref)) {
        fail(ErrorCode::UNSUPPORTED, "PDF opening destination is outside the page tree");
      }
      // Fixed-page clients select the initial page themselves. Validate this
      // local destination as metadata and never execute opening actions.
    }

    if (const auto *outline = optional(root, "Outlines")) {
      const auto &items = dictionary(*outline);

      keys(items, {"Type", "First", "Last", "Count"});
      if (const auto *type = optional(items, "Type"); type && !named(*type, "Outlines"))
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF outline root");
      if (const auto *first = optional(items, "First")) {
        readOutline(first, 0);
      } else if (!items.empty() && !optional(items, "Count") && !optional(items, "Type")) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF outline root");
      }
    }

    checkRanges();

    if (building) {
      building->entries.swap(entries);
      building->objects.swap(objects);
      building->packedStreams.swap(packedStreams);
      building->ranges.swap(ranges);
    }

    return std::move(data);
  }

private:
  struct Inherited {
    std::optional<std::array<double, 4>> media;
    std::optional<std::array<double, 4>> crop;
    const Value *resources{};
    unsigned rotation{};
  };

  Parsed data;
  Budget budget;
  const Inflate &inflate;
  std::map<Ref, std::size_t> pageNumbers;
  std::set<Ref> outlineVisited;
  std::set<Ref> destinationVisited;
  std::map<std::string, const Value *, std::less<>> destinations;
  FontCache fonts;
  std::string_view source;
  std::size_t xrefOffset{};
  std::map<std::size_t, Entry> entries;
  std::map<std::size_t, Object> objects;
  std::map<std::size_t, PackedStream> packedStreams;
  std::vector<std::pair<std::size_t, std::size_t>> ranges;
  std::set<Ref> visited;
  PageDirectory *building{};
  const PageDirectory *base{};

  void checkRanges() {
    std::sort(ranges.begin(), ranges.end());

    for (std::size_t i = 0; i < ranges.size(); ++i) {
      budget.charge();
      const auto &range = ranges[i];

      if (i && range.first < ranges[i - 1].second) {
        fail(ErrorCode::INVALID, "Overlapping PDF object byte ranges");
      }

      if (base) {
        const auto next = std::lower_bound(base->ranges.begin(), base->ranges.end(), range);
        if ((next != base->ranges.end() && next->first < range.second) ||
            (next != base->ranges.begin() && std::prev(next)->second > range.first)) {
          fail(ErrorCode::INVALID, "PDF page object overlaps the document index");
        }
      }
    }
  }

  bool linearizedStreams{};
  std::size_t linearizedEnd{};

  bool leadingLinearization(std::size_t firstIndex) {
    Lexer first(source.substr(0, firstIndex), budget);
    const auto id = first.integer();
    const auto generation = first.integer();

    if (!id || generation > 65535 || !first.take("obj")) {
      return false;
    }

    const auto parameters = first.parse();

    if (parameters.kind != Kind::DICTIONARY || !first.take("endobj")) {
      return false;
    }

    first.skip();
    const auto *version = optional(parameters.dictionary, "Linearized");
    const auto *length = optional(parameters.dictionary, "L");

    if (first.position != firstIndex || !version || version->kind != Kind::NUMBER || std::floor(version->number) != 1 ||
        !length) {
      return false;
    }

    const auto revisionLength = positive(*length);
    if (revisionLength > source.size() || revisionLength <= firstIndex) {
      return false;
    }

    // Incremental updates may follow the original linearized revision. Its
    // declared length must still identify a complete revision whose final
    // locator selects this first-page section.
    auto end = revisionLength;
    while (end && space(static_cast<unsigned char>(source[end - 1]))) {
      --end;
    }

    if (end < 5 || source.substr(end - 5, 5) != "%%EOF") {
      return false;
    }

    const auto start = source.rfind("startxref", end - 5);
    if (start == std::string_view::npos || start <= firstIndex) {
      return false;
    }

    Lexer locator(source.substr(0, end - 5), budget, start + 9);
    const auto offset = locator.integer();
    locator.skip();

    if (offset != firstIndex || locator.position != end - 5) {
      return false;
    }

    linearizedEnd = revisionLength;

    return true;
  }

  Value readIndices(std::size_t lastStart) {
    const auto firstIndex = xrefOffset;
    std::set<std::size_t> offsets;
    Value newest;
    bool first = true;

    while (true) {
      budget.charge();
      if (offsets.size() >= data.limits.maxDepth) {
        fail(ErrorCode::LIMIT, "PDF revision depth exceeded");
      }

      budget.allocate(128);
      if (!offsets.insert(xrefOffset).second) {
        fail(ErrorCode::INVALID, "Cyclic PDF xref chain");
      }

      Lexer xref(source, budget, xrefOffset);
      const bool classic = xref.take("xref");
      auto trailer = classic ? classicIndex(xref) : streamIndex(xref, source.size());
      xref.skip();

      if (first && xref.position != lastStart) {
        if (!leadingLinearization(firstIndex)) {
          fail(ErrorCode::INVALID, "Invalid PDF first-page cross-reference layout");
        }

        linearizedStreams = true;
      }

      const auto *previous = optional(trailer.dictionary, "Prev");
      if (previous && data.limits.basicStructureOnly) {
        fail(ErrorCode::UNSUPPORTED, "Multiple xref sections require the extended PDF profile");
      }
      const auto previousOffset = previous ? std::optional(positive(*previous)) : std::nullopt;

      if (first) {
        newest = std::move(trailer);
        first = false;
      } else {
        for (const auto key : {"Root", "Info", "Encrypt"}) {
          if (!optional(newest.dictionary, key)) {
            if (const auto *inherited = optional(trailer.dictionary, key)) {
              budget.allocate(sizeof(Value) + 128);
              newest.dictionary.emplace(key, *inherited);
            }
          }
        }
      }

      if (!previousOffset) {
        break;
      }

      const auto offset = *previousOffset;
      if (!offset || offset >= source.size()) {
        fail(ErrorCode::INVALID, "Invalid PDF previous xref offset");
      }

      if (offset >= xrefOffset) {
        if (!leadingLinearization(xrefOffset) || offset >= linearizedEnd) {
          fail(ErrorCode::INVALID, "Invalid PDF previous xref offset");
        }

        linearizedStreams = true;
      }

      xrefOffset = offset;
    }

    for (const auto &[id, entry] : entries) {
      budget.charge();
      if (!entry.active || entry.packed) {
        continue;
      }

      if (!linearizedStreams && entry.offset > firstIndex) {
        fail(ErrorCode::INVALID, "PDF xref points beyond its revision");
      }

      Lexer header(source, budget, entry.offset);
      if (header.integer() != id || header.integer() != entry.generation || !header.take("obj")) {
        fail(ErrorCode::INVALID, "PDF xref does not point to the named object");
      }
    }

    xrefOffset = firstIndex;
    if (optional(newest.dictionary, "Encrypt")) {
      fail(ErrorCode::UNSUPPORTED, "Encrypted PDFs require a compatible engine");
    }

    return newest;
  }

  Value classicIndex(Lexer &xref) {
    std::map<std::size_t, Entry> section;
    bool forwardOffsets{};

    while (!xref.take("trailer")) {
      const auto first = xref.integer();
      const auto count = xref.integer();

      if (first > data.limits.maxObjects || count > data.limits.maxObjects - first) {
        fail(ErrorCode::LIMIT, "PDF xref object limit exceeded");
      }

      for (std::size_t index = 0; index < count; ++index) {
        const auto offset = xref.integer();
        const auto generation = xref.integer();
        const auto state = xref.word();

        if (state != "n" && state != "f") {
          fail(ErrorCode::INVALID, "Invalid PDF xref entry");
        }

        if (generation > 65535 || (state == "n" && (offset == 0 || offset >= source.size()))) {
          fail(ErrorCode::INVALID, "Invalid PDF xref offset or generation");
        }

        forwardOffsets |= state == "n" && offset >= xrefOffset;

        budget.allocate(sizeof(Entry) + 128);

        if (!section.emplace(first + index, Entry{offset, generation, state == "n"}).second) {
          fail(ErrorCode::UNSUPPORTED, "Overlapping PDF xref sections require a compatible engine");
        }
      }
    }

    auto trailer = xref.parse();

    if (trailer.kind != Kind::DICTIONARY) {
      fail(ErrorCode::INVALID, "Missing PDF trailer dictionary");
    }

    if (forwardOffsets) {
      if (!leadingLinearization(xrefOffset)) {
        fail(ErrorCode::INVALID, "Invalid PDF xref offset or generation");
      }

      const auto *previous = optional(trailer.dictionary, "Prev");
      if (!previous || positive(*previous) <= xrefOffset || positive(*previous) >= source.size()) {
        fail(ErrorCode::INVALID, "Invalid linearized main xref locator");
      }

      if (data.limits.basicStructureOnly) {
        fail(ErrorCode::UNSUPPORTED, "Linearized PDF requires the extended profile");
      }

      for (const auto &[id, entry] : section) {
        budget.charge();
        if (entry.active && entry.offset >= linearizedEnd) {
          fail(ErrorCode::INVALID, "PDF xref row exceeds its linearized revision");
        }
      }

      linearizedStreams = true;
    }

    keys(trailer.dictionary, {"Size", "Root", "Info", "ID", "Prev", "Encrypt", "XRefStm", "DocChecksum"});
    if (data.limits.basicStructureOnly && optional(trailer.dictionary, "DocChecksum")) {
      fail(ErrorCode::UNSUPPORTED, "Trailer metadata requires the extended PDF profile");
    }

    if (const auto *supplement = optional(trailer.dictionary, "XRefStm")) {
      if (data.limits.basicStructureOnly) {
        fail(ErrorCode::UNSUPPORTED, "Hybrid PDF requires the extended profile");
      }

      const auto offset = positive(*supplement);
      if (!offset || offset >= source.size() || offset == xrefOffset ||
          (offset > xrefOffset && (!leadingLinearization(xrefOffset) || offset >= linearizedEnd))) {
        fail(ErrorCode::INVALID, "Invalid supplemental PDF xref locator");
      }

      // A stream supplements its own classic section before that revision is
      // merged. Its rows override that table, while every newer revision keeps
      // precedence over both. No page objects have been materialized yet.
      const auto tableOffset = xrefOffset;
      auto newer = std::move(entries);
      entries = std::move(section);
      xrefOffset = offset;
      Lexer hybrid(source, budget, offset);
      streamIndex(hybrid, source.size(), true);
      xrefOffset = tableOffset;
      section = std::move(entries);
      entries = std::move(newer);
    }

    budget.allocate(2 * sizeof(std::pair<std::size_t, std::size_t>));
    ranges.emplace_back(xrefOffset, xref.position);
    // Transfer map nodes, retaining the already selected newer revisions.
    entries.merge(section);

    return trailer;
  }

  Value streamIndex(Lexer &xref, std::size_t start, bool supplement = false) {
    // Bootstrap the last object directly. Its dictionary defines the index
    // needed for all other lookups. Its own length and filter must be direct.
    const auto id = xref.integer();
    const auto generation = xref.integer();
    if (!id || generation != 0 || !xref.take("obj"))
      fail(ErrorCode::INVALID, "Invalid xref object header");
    Object object;
    object.value = xref.parse();
    if (!xref.take("stream"))
      fail(ErrorCode::INVALID, "Missing xref stream");
    readStream(xref, object, start, false);
    if (!xref.take("endobj"))
      fail(ErrorCode::INVALID, "Missing xref object terminator");
    if (const auto *filter = optional(object.value.dictionary, "Filter"); filter && filter->kind == Kind::REFERENCE)
      fail(ErrorCode::UNSUPPORTED, "Indirect xref filter");
    std::map<std::size_t, Entry> section;
    readXref(resources(), object, source.size(), section);
    const auto self = section.find(id);
    const auto tableSelf = entries.find(id);
    const Entry *selfEntry = self != section.end()                      ? &self->second
                             : supplement && tableSelf != entries.end() ? &tableSelf->second
                                                                        : nullptr;
    if ((!selfEntry && !supplement) || (selfEntry && (!selfEntry->active || selfEntry->packed ||
                                                      selfEntry->generation != 0 || selfEntry->offset != xrefOffset))) {
      fail(ErrorCode::INVALID, "Missing xref self entry");
    }

    if (supplement) {
      for (auto &[number, entry] : section) {
        entries.insert_or_assign(number, std::move(entry));
      }
    } else {
      entries.merge(section);
    }
    budget.allocate(2 * sizeof(std::pair<std::size_t, std::size_t>));
    ranges.emplace_back(xrefOffset, xref.position);
    return std::move(object.value);
  }

  void readStream(Lexer &lexer, Object &parsed, std::size_t limit, bool allowIndirect) {
    if (parsed.value.kind != Kind::DICTIONARY) {
      fail(ErrorCode::INVALID, "PDF stream is missing its dictionary");
    }

    const auto &field = required(parsed.value.dictionary, "Length");

    if (field.kind == Kind::REFERENCE && !allowIndirect) {
      fail(ErrorCode::UNSUPPORTED, "Indirect PDF stream lengths require a compatible engine");
    }

    const auto &length = resolve(field);
    if (length.kind != Kind::NUMBER || length.number < 0 || length.number > static_cast<double>(source.size()) ||
        std::floor(length.number) != length.number) {
      fail(ErrorCode::INVALID, "Invalid PDF stream length");
    }

    if (lexer.position < source.size() && source[lexer.position] == '\r') {
      ++lexer.position;

      if (lexer.position < source.size() && source[lexer.position] == '\n') {
        ++lexer.position;
      }
    } else if (lexer.position < source.size() && source[lexer.position] == '\n') {
      ++lexer.position;
    } else {
      fail(ErrorCode::INVALID, "Missing PDF stream line ending");
    }

    parsed.stream = true;
    parsed.streamOffset = lexer.position;
    parsed.streamLength = static_cast<std::size_t>(length.number);

    if (lexer.position > limit || parsed.streamLength > limit - lexer.position) {
      fail(ErrorCode::INVALID, "PDF stream extends past its source");
    }

    lexer.position += parsed.streamLength;

    if (!lexer.take("endstream")) {
      fail(ErrorCode::INVALID, "Missing PDF stream terminator");
    }
  }

  std::set<Ref> reading;

  const PackedStream &packedStream(std::size_t container, std::size_t generation) {
    if (base) {
      if (const auto known = base->packedStreams.find(container); known != base->packedStreams.end()) {
        return known->second;
      }
    }

    if (const auto found = packedStreams.find(container); found != packedStreams.end()) {
      return found->second;
    }

    const auto &streamObject = object(Ref{container, generation});
    auto decoded = readPackedStream(resources(), streamObject);
    budget.allocate(sizeof(PackedStream) + 128);

    return packedStreams.emplace(container, std::move(decoded)).first->second;
  }

  const Object &object(Ref reference) {
    budget.charge();
    const auto &directory = base ? base->entries : entries;
    const auto found = directory.find(reference.object);

    if (found == directory.end() || !found->second.active || found->second.generation != reference.generation) {
      fail(ErrorCode::INVALID, "Missing PDF indirect object");
    }

    if (base) {
      if (const auto known = base->objects.find(reference.object); known != base->objects.end()) {
        return known->second;
      }
    }

    if (const auto parsed = objects.find(reference.object); parsed != objects.end()) {
      return parsed->second;
    }

    if (found->second.packed) {
      const auto container = found->second.offset;
      const auto streamEntry = directory.find(container);
      if (streamEntry == directory.end() || !streamEntry->second.active || streamEntry->second.packed) {
        fail(ErrorCode::INVALID, "Missing PDF object stream");
      }
      const auto &packed = packedStream(container, streamEntry->second.generation);
      unpackObjectStream(resources(), container, directory, objects, packed, reference.object);
      const auto unpacked = objects.find(reference.object);
      if (unpacked == objects.end()) {
        fail(ErrorCode::INVALID, "Unresolved packed PDF object");
      }
      return unpacked->second;
    }
    if (reading.size() >= data.limits.maxDepth)
      fail(ErrorCode::LIMIT, "PDF indirect length depth limit");
    if (!reading.insert(reference).second)
      fail(ErrorCode::INVALID, "Recursive PDF stream length");
    Lexer lexer(source, budget, found->second.offset);

    if (lexer.integer() != reference.object || lexer.integer() != reference.generation || !lexer.take("obj")) {
      fail(ErrorCode::INVALID, "PDF xref does not point to the named object");
    }

    Object parsed;
    parsed.value = lexer.parse();
    lexer.skip();

    if (lexer.take("stream")) {
      readStream(lexer, parsed, source.size(), true);
    }

    if (!lexer.take("endobj")) {
      fail(ErrorCode::INVALID, "Missing PDF object terminator");
    }

    budget.allocate(sizeof(Object) + 128);
    reading.erase(reference);
    ranges.emplace_back(found->second.offset, lexer.position);

    return objects.emplace(reference.object, std::move(parsed)).first->second;
  }

  const Value &resolve(const Value &value) {
    auto *resolved = &value;

    for (std::size_t depth = 0; resolved->kind == Kind::REFERENCE; ++depth) {
      if (depth >= data.limits.maxDepth) {
        fail(ErrorCode::LIMIT, "PDF reference depth exceeded");
      }

      const auto &indirect = object(resolved->ref);

      if (indirect.stream) {
        fail(ErrorCode::INVALID, "PDF stream used as a plain value");
      }

      resolved = &indirect.value;
    }

    return *resolved;
  }

  const Dictionary &dictionary(const Value &value) {
    const auto &resolved = resolve(value);

    if (resolved.kind != Kind::DICTIONARY) {
      fail(ErrorCode::INVALID, "Expected PDF dictionary");
    }

    return resolved.dictionary;
  }

  std::array<double, 4> box(const Value &value) {
    const auto &resolved = resolve(value);

    if (resolved.kind != Kind::ARRAY || resolved.array.size() != 4) {
      fail(ErrorCode::INVALID, "Invalid PDF page box");
    }

    std::array<double, 4> result;

    for (std::size_t index = 0; index < 4; ++index) {
      const auto &number = resolve(resolved.array[index]);

      if (number.kind != Kind::NUMBER) {
        fail(ErrorCode::INVALID, "Invalid PDF page box coordinate");
      }

      result[index] = number.number;
    }

    if (result[2] <= result[0] || result[3] <= result[1]) {
      fail(ErrorCode::UNSUPPORTED, "Empty PDF page boxes require a compatible engine");
    }

    return result;
  }

  const Object &stream(const Value &value) {
    if (value.kind != Kind::REFERENCE) {
      fail(ErrorCode::UNSUPPORTED, "Direct PDF content streams require a compatible engine");
    }

    const auto &result = object(value.ref);

    if (!result.stream) {
      fail(ErrorCode::INVALID, "Expected PDF stream object");
    }

    return result;
  }

  void visit(const Value &reference, Inherited inherited, std::optional<Ref> parent, std::size_t depth) {
    budget.charge();

    if (depth >= data.limits.maxDepth) {
      fail(ErrorCode::LIMIT, "PDF page tree depth exceeded");
    }

    if (reference.kind != Kind::REFERENCE || !visited.insert(reference.ref).second) {
      fail(ErrorCode::INVALID, "PDF page tree has duplicate or cyclic entries");
    }

    const auto &node = dictionary(reference);
    const auto &type = required(node, "Type");

    if (!named(type, "Pages") && !named(type, "Page")) {
      fail(ErrorCode::INVALID, "Invalid PDF page tree type");
    }

    keys(node, named(type, "Pages")
                 ? std::initializer_list<std::string_view>{"Type", "Parent", "Kids", "Count", "MediaBox", "CropBox",
                                                           "Rotate", "Resources", "ITXT"}
                 : std::initializer_list<std::string_view>{"Type",
                                                           "Parent",
                                                           "MediaBox",
                                                           "CropBox",
                                                           "Rotate",
                                                           "Resources",
                                                           "Contents",
                                                           "ArtBox",
                                                           "BleedBox",
                                                           "TrimBox",
                                                           "StructParents",
                                                           "Tabs",
                                                           "LastModified",
                                                           "Metadata",
                                                           "Annots",
                                                           "Thumb",
                                                           "Group",
                                                           "PieceInfo",
                                                           "ID",
                                                           "PZ",
                                                           "QITE_pageid",
                                                           "ICNValidStructure",
                                                           "ITXT",
                                                           "Margins",
                                                           "B",
                                                           "CREO_Tools",
                                                           "HDAG_Tools"});

    if (data.limits.basicStructureOnly) {
      for (const auto key : {"PieceInfo", "ID", "PZ", "QITE_pageid", "ICNValidStructure", "ITXT", "Margins", "B",
                             "CREO_Tools", "HDAG_Tools"}) {
        if (optional(node, key)) {
          fail(ErrorCode::UNSUPPORTED, "Page metadata requires the extended PDF profile");
        }
      }
    }

    const auto *actualParent = optional(node, "Parent");

    if ((parent && (!actualParent || actualParent->kind != Kind::REFERENCE || actualParent->ref != *parent)) ||
        (!parent && actualParent)) {
      fail(ErrorCode::INVALID, "Inconsistent PDF page parent");
    }

    if (const auto *media = optional(node, "MediaBox")) {
      inherited.media = box(*media);
    }

    if (const auto *crop = optional(node, "CropBox")) {
      inherited.crop = box(*crop);
    }

    if (const auto *rotation = optional(node, "Rotate")) {
      const auto &value = resolve(*rotation);

      if (value.kind != Kind::NUMBER || value.number < -36000 || value.number > 36000 ||
          std::floor(value.number) != value.number || std::fmod(value.number, 90) != 0) {
        fail(ErrorCode::INVALID, "Invalid PDF page rotation");
      }

      inherited.rotation = static_cast<unsigned>((static_cast<int>(value.number) % 360 + 360) % 360);
    }

    if (const auto *resources = optional(node, "Resources")) {
      inherited.resources = resources;
    }

    if (named(type, "Pages")) {
      const auto &kids = resolve(required(node, "Kids"));

      if (kids.kind != Kind::ARRAY) {
        fail(ErrorCode::INVALID, "Invalid PDF page children");
      }

      const auto before = data.pages.size();

      for (const auto &child : kids.array) {
        visit(child, inherited, reference.ref, depth + 1);
      }

      if (positive(resolve(required(node, "Count"))) != data.pages.size() - before) {
        fail(ErrorCode::INVALID, "Inconsistent PDF page count");
      }

      return;
    }

    if (const auto *group = optional(node, "Group")) {
      const auto &fields = dictionary(*group);
      keys(fields, {"Type", "S", "CS", "I", "K"});
      if (!named(required(fields, "S"), "Transparency")) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF page group");
      }

      if (const auto *flag = optional(fields, "K"); flag && (flag->kind != Kind::BOOLEAN || flag->number != 0)) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF page knockout group");
      }
      // A top-level page has no previous page as its backdrop. The renderer
      // already starts a fresh RGB surface for each page. This is not true
      // of a nested Form XObject, which has its own isolation rules.
      if (const auto *flag = optional(fields, "I")) {
        const auto *space = optional(fields, "CS");
        if (flag->kind != Kind::BOOLEAN ||
            (flag->number != 0 && (data.limits.basicStructureOnly || !space || !named(resolve(*space), "DeviceRGB")))) {
          fail(ErrorCode::UNSUPPORTED, "Unsupported PDF page isolation or blending color space");
        }
      }
    }

    if (const auto *annotations = optional(node, "Annots")) {
      if (data.limits.basicStructureOnly) {
        fail(ErrorCode::UNSUPPORTED, "Page annotations require the extended PDF profile");
      }
      const auto &list = resolve(*annotations);
      if (list.kind != Kind::ARRAY) {
        fail(ErrorCode::INVALID, "Expected PDF annotation array");
      }
      for (const auto &annotation : list.array) {
        const auto &fields = dictionary(annotation);
        if (!named(required(fields, "Subtype"), "Link") || optional(fields, "AP")) {
          fail(ErrorCode::UNSUPPORTED, "PDF annotation appearance requires a compatible engine");
        }

        // Links with no visible border are inert in the fixed-page raster.
        // Keep visible annotations outside the supported profile.
        if (const auto *style = optional(fields, "BS")) {
          const auto &width = resolve(required(dictionary(*style), "W"));
          if (width.kind != Kind::NUMBER || width.number != 0) {
            fail(ErrorCode::UNSUPPORTED, "Visible PDF link borders require a compatible engine");
          }
        } else if (const auto *border = optional(fields, "Border")) {
          const auto &values = resolve(*border);
          if (values.kind != Kind::ARRAY || values.array.size() < 3 || values.array.size() > 4) {
            fail(ErrorCode::INVALID, "Invalid PDF annotation border");
          }

          const auto &width = resolve(values.array[2]);
          if (width.kind != Kind::NUMBER || width.number != 0) {
            fail(ErrorCode::UNSUPPORTED, "Visible PDF link borders require a compatible engine");
          }
        } else {
          fail(ErrorCode::UNSUPPORTED, "Default PDF link borders require a compatible engine");
        }
      }
    }

    if (!inherited.media) {
      fail(ErrorCode::INVALID, "Missing PDF MediaBox");
    }

    if (data.pages.size() >= data.limits.maxPages) {
      fail(ErrorCode::LIMIT, "PDF page count limit exceeded");
    }

    const auto &media = *inherited.media;
    const auto visible = inherited.crop.value_or(media);
    const Box crop{std::max(media[0], visible[0]), std::max(media[1], visible[1]), std::min(media[2], visible[2]),
                   std::min(media[3], visible[3])};
    const auto width = crop.right - crop.left;
    const auto height = crop.top - crop.bottom;

    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0) {
      fail(ErrorCode::UNSUPPORTED, "Empty or unrepresentable PDF CropBox");
    }

    budget.allocate(sizeof(Page) + sizeof(PageInfo) + 128);
    pageNumbers.emplace(reference.ref, data.pages.size());
    data.pages.push_back({width, height, inherited.rotation});
    const Dictionary empty;
    const auto *contents = optional(node, "Contents");
    if (contents && contents->kind == Kind::REFERENCE && !object(contents->ref).stream) {
      contents = &resolve(*contents);
    }
    const auto *local = inherited.resources ? &dictionary(*inherited.resources) : nullptr;
    if (building) {
      budget.allocate(2 * sizeof(PageDirectory::Recipe));
      building->recipes.push_back({contents, local, crop});
    } else {
      data.programs.push_back(compilePage(resources(), contents, local ? *local : empty, crop, fonts));
    }
  }

  Resources resources() {
    const std::span bytes(reinterpret_cast<const std::uint8_t *>(source.data()), source.size());

    return {budget, inflate, bytes,
            [this](const Value &v) -> const Value & {
              return resolve(v);
            },
            [this](const Value &v) -> const Object & {
              return stream(v);
            }};
  }

  void readDestinations(const Value &node, std::size_t depth) {
    budget.charge();
    if (depth >= data.limits.maxDepth || destinations.size() >= data.limits.maxObjects) {
      fail(ErrorCode::LIMIT, "PDF destination tree limit exceeded");
    }

    if (node.kind == Kind::REFERENCE) {
      budget.allocate(128);
      if (!destinationVisited.insert(node.ref).second) {
        fail(ErrorCode::INVALID, "Cyclic PDF destination tree");
      }
    }

    const auto &fields = dictionary(node);
    keys(fields, {"Names", "Kids", "Limits"});
    if (const auto *kids = optional(fields, "Kids")) {
      const auto &children = resolve(*kids);
      if (children.kind != Kind::ARRAY || optional(fields, "Names")) {
        fail(ErrorCode::INVALID, "Invalid PDF destination tree branch");
      }

      for (const auto &child : children.array) {
        readDestinations(child, depth + 1);
      }
    } else {
      const auto &names = resolve(required(fields, "Names"));
      if (names.kind != Kind::ARRAY || names.array.size() % 2) {
        fail(ErrorCode::INVALID, "Invalid PDF destination tree leaf");
      }

      for (std::size_t i = 0; i < names.array.size(); i += 2) {
        const auto &name = resolve(names.array[i]);
        if (name.kind != Kind::STRING || destinations.size() >= data.limits.maxObjects) {
          fail(ErrorCode::INVALID, "Invalid PDF named destination");
        }

        budget.allocate(name.text.size() + 128);
        if (!destinations.emplace(name.text, &names.array[i + 1]).second) {
          fail(ErrorCode::INVALID, "Duplicate PDF named destination");
        }
      }
    }
  }

  void readOutline(const Value *current, unsigned depth) {
    while (current) {
      budget.charge();
      if (depth >= data.limits.maxDepth ||
          outlineVisited.size() >= std::min(data.limits.maxObjects, data.limits.maxOutlineEntries)) {
        fail(ErrorCode::LIMIT, "PDF outline limit exceeded");
      }
      if (current->kind != Kind::REFERENCE || !outlineVisited.insert(current->ref).second) {
        fail(ErrorCode::UNSUPPORTED, "PDF outline must be an acyclic tree");
      }
      budget.allocate(sizeof(Bookmark) + 128);
      const auto &item = dictionary(*current);
      const auto *destination = optional(item, "Dest");
      if (const auto *action = optional(item, "A")) {
        const auto &fields = dictionary(*action);
        if (!named(required(fields, "S"), "GoTo") || destination) {
          fail(ErrorCode::UNSUPPORTED, "Only local PDF outline actions are supported");
        }
        destination = optional(fields, "D");
      }
      if (destination) {
        auto targetValue = &resolve(*destination);
        if (targetValue->kind == Kind::STRING || targetValue->kind == Kind::NAME) {
          const auto namedTarget = destinations.find(targetValue->text);
          if (namedTarget == destinations.end()) {
            fail(ErrorCode::INVALID, "Missing PDF named destination");
          }

          targetValue = &resolve(*namedTarget->second);
        }

        if (targetValue->kind == Kind::DICTIONARY) {
          targetValue = &resolve(required(targetValue->dictionary, "D"));
        }

        const auto &target = *targetValue;
        if (target.kind != Kind::ARRAY || target.array.empty() || target.array.front().kind != Kind::REFERENCE) {
          fail(ErrorCode::UNSUPPORTED, "Expected a local PDF page destination");
        }
        const auto page = pageNumbers.find(target.array.front().ref);
        if (page == pageNumbers.end()) {
          fail(ErrorCode::UNSUPPORTED, "Outline target is outside the page tree");
        }
        auto label = titleText(resolve(required(item, "Title")), budget);
        if (!label.empty()) {
          data.bookmarks.push_back({std::move(label), page->second, depth});
        }
      }
      if (const auto *child = optional(item, "First")) {
        readOutline(child, depth + 1);
      }
      current = optional(item, "Next");
    }
  }
};

void validateSource(std::size_t size, const Limits &limits, std::stop_token stop) {
  cancelled(stop);

  if (limits.maxFileBytes == 0 || limits.maxObjects == 0 || limits.maxPages == 0 || limits.maxDepth == 0 ||
      limits.maxSyntaxBytes == 0 || limits.maxWorkUnits == 0 || limits.maxDecodedBytes == 0 ||
      limits.maxOutlineEntries == 0) {
    fail(ErrorCode::LIMIT, "PDF limits must be positive");
  }

  constexpr std::size_t MAX_SUPPORTED_DEPTH = 256;

  if (limits.maxDepth > MAX_SUPPORTED_DEPTH) {
    fail(ErrorCode::LIMIT, "PDF syntax depth exceeds the implementation ceiling");
  }

  if (size > limits.maxFileBytes) {
    fail(ErrorCode::LIMIT, "PDF source exceeds its byte limit");
  }
}
} // namespace

struct Document::Impl : Parsed {
  explicit Impl(Parsed parsed) : Parsed(std::move(parsed)) {
  }
};

Error::Error(ErrorCode code, std::string message) : std::runtime_error(std::move(message)), code_(code) {
}

ErrorCode Error::code() const noexcept {
  return code_;
}

Document::Document(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {
}

Document Document::open(std::vector<std::uint8_t> bytes, Limits limits, std::stop_token stop) {
  return open(std::move(bytes), limits, stop, {});
}

Document Document::open(std::vector<std::uint8_t> bytes, Limits limits, std::stop_token stop, const Inflate &inflate) {
  validateSource(bytes.size(), limits, stop);

  return Document(std::make_shared<const Impl>(Parser(std::move(bytes), limits, stop, inflate).run()));
}

std::span<const PageInfo> Document::pages() const noexcept {
  return impl_->pages;
}

const std::string &Document::title() const noexcept {
  return impl_->title;
}

Image Document::renderPage(std::size_t index, std::size_t width, std::size_t height, const DecodeImage &decode,
                           const AdmitPixels &admit, std::stop_token stop) const {
  // Retain the immutable source even if a reentrant callback replaces its caller's document.
  const auto owner = impl_;
  cancelled(stop);

  if (index >= owner->programs.size()) {
    fail(ErrorCode::INVALID, "PDF page index is outside the document");
  }

  return render(owner->programs[index], owner->pages[index].rotation, owner->bytes, width, height, owner->limits,
                decode, admit, stop);
}

std::span<const Bookmark> Document::outline() const noexcept {
  return impl_->bookmarks;
}

const std::string &Document::pageText(std::size_t index) const {
  if (index >= impl_->programs.size()) {
    fail(ErrorCode::INVALID, "PDF page index is outside the document");
  }
  return impl_->programs[index].text;
}

struct IndexedDocument::Impl {
  PageDirectory directory;
  Parsed data;

  Impl(std::vector<std::uint8_t> bytes, Limits limits, std::stop_token stop, const Inflate &inflate)
      : data(Parser(std::move(bytes), limits, stop, inflate).run(&directory)) {
  }
};

IndexedDocument::IndexedDocument(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {
}

IndexedDocument IndexedDocument::open(std::vector<std::uint8_t> bytes, Limits limits, std::stop_token stop,
                                      const Inflate &inflate) {
  validateSource(bytes.size(), limits, stop);

  return IndexedDocument(std::make_shared<const Impl>(std::move(bytes), limits, stop, inflate));
}

std::span<const PageInfo> IndexedDocument::pages() const noexcept {
  return impl_->data.pages;
}

std::span<const Bookmark> IndexedDocument::outline() const noexcept {
  return impl_->data.bookmarks;
}

const std::string &IndexedDocument::title() const noexcept {
  return impl_->data.title;
}

std::string IndexedDocument::pageText(std::size_t index, const Inflate &inflate, std::stop_token stop) const {
  const auto owner = impl_;

  return Parser(owner->data, owner->directory, stop, inflate).compile(index).text;
}

Image IndexedDocument::renderPage(std::size_t index, std::size_t width, std::size_t height, const Inflate &inflate,
                                  const DecodeImage &decode, const AdmitPixels &admit, std::stop_token stop) const {
  const auto owner = impl_;
  const auto &data = owner->data;
  const auto page = Parser(data, owner->directory, stop, inflate).compile(index);

  return render(page, data.pages[index].rotation, data.bytes, width, height, data.limits, decode, admit, stop);
}
} // namespace reader_pdf
