// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "syntax.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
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

  if (std::any_of(text.begin(), text.end(), [](unsigned char ch) {
        return ch >= 128;
      })) {
    fail(ErrorCode::UNSUPPORTED, "Non-ASCII PDFDocEncoding Title requires a compatible PDF engine");
  }

  std::string result;
  bool pendingSpace{};

  for (const auto ch : text) {
    if (ch == 0) {
      break;
    }

    metadataScalar(result, static_cast<unsigned char>(ch), pendingSpace);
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

class Parser {
public:
  Parser(std::vector<std::uint8_t> bytes, Limits limits, std::stop_token stop, const Inflate &inflate)
      : data{limits, std::move(bytes), {}, {}, {}, {}}, budget{limits, stop}, inflate(inflate),
        source(reinterpret_cast<const char *>(data.bytes.data()), data.bytes.size()) {
  }

  Parsed run() {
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

    Lexer xref(source, budget, xrefOffset);

    auto trailer = xref.take("xref") ? classicIndex(xref) : streamIndex(xref, start);
    const auto count = positive(required(trailer.dictionary, "Size"));

    if (count > data.limits.maxObjects || entries.empty() || entries.rbegin()->first >= count || !entries.contains(0) ||
        entries.at(0).active) {
      fail(ErrorCode::INVALID, "Inconsistent PDF xref size");
    }

    xref.skip();

    if (xref.position != start) {
      fail(ErrorCode::UNSUPPORTED, "Additional PDF revision data requires a compatible engine");
    }

    for (const auto &[index, entry] : entries) {
      if (entry.active && !entry.packed) {
        object(Ref{index, entry.generation});
      }
    }

    unpackObjects(resources(), entries, objects);
    std::sort(ranges.begin(), ranges.end());

    for (std::size_t index = 1; index < ranges.size(); ++index) {
      if (ranges[index].first < ranges[index - 1].second) {
        fail(ErrorCode::INVALID, "Overlapping PDF object byte ranges");
      }
    }

    const auto &root = dictionary(required(trailer.dictionary, "Root"));
    keys(root,
         {"Type", "Pages", "Version", "Outlines", "PageMode", "PageLayout", "Lang", "Metadata", "ViewerPreferences"});

    if (!named(required(root, "Type"), "Catalog")) {
      fail(ErrorCode::INVALID, "Missing PDF catalog type");
    }

    if (const auto *info = optional(trailer.dictionary, "Info")) {
      const auto &values = dictionary(*info);
      keys(values,
           {"Title", "Author", "Subject", "Keywords", "Creator", "Producer", "CreationDate", "ModDate", "Trapped"});

      if (const auto *title = optional(values, "Title")) {
        data.title = titleText(resolve(*title), budget);
      }
    }

    Inherited inherited;
    visit(required(root, "Pages"), inherited, {}, 0);

    if (data.pages.empty()) {
      fail(ErrorCode::UNSUPPORTED, "PDF contains no supported pages");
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
  FontCache fonts;
  std::string_view source;
  std::size_t xrefOffset{};
  std::map<std::size_t, Entry> entries;
  std::map<std::size_t, Object> objects;
  std::vector<std::pair<std::size_t, std::size_t>> ranges;
  std::set<Ref> visited;

  bool linearizedIndex(const Value &trailer) {
    const auto *previous = optional(trailer.dictionary, "Prev");

    if (!previous) {
      return false;
    }

    const auto previousOffset = positive(*previous);

    if (previousOffset <= xrefOffset || previousOffset >= source.size()) {
      return false;
    }

    Lexer mainIndex(source, budget, previousOffset);

    if (!mainIndex.take("xref")) {
      return false;
    }

    // Only inspect the leading dictionary after encountering forward xref rows.
    // Normal documents keep their existing single-pass object classification.
    // Use the ordinary lexer/budget so depth, storage, work and cancellation
    // retain the same error categories during this bounded recognition.
    Lexer first(source.substr(0, xrefOffset), budget);
    const auto object = first.integer();
    const auto generation = first.integer();

    if (!object || generation || !first.take("obj")) {
      return false;
    }

    const auto parameters = first.parse();

    if (parameters.kind != Kind::DICTIONARY || !first.take("endobj")) {
      return false;
    }

    first.skip();

    if (first.position != xrefOffset) {
      return false;
    }

    const auto *version = optional(parameters.dictionary, "Linearized");
    const auto *length = optional(parameters.dictionary, "L");

    if (!version || version->kind != Kind::NUMBER || std::floor(version->number) != 1 || !length ||
        positive(*length) != source.size()) {
      return false;
    }

    // A recognized profile must not hide a corrupt forward object locator.
    // Validate only object headers here; never expand streams or publish objects.
    for (const auto &[id, entry] : entries) {
      if (!entry.active || entry.offset < xrefOffset) {
        continue;
      }

      if (entry.offset >= previousOffset) {
        fail(ErrorCode::INVALID, "Invalid PDF xref offset or generation");
      }

      Lexer objectHeader(source.substr(0, previousOffset), budget, entry.offset);

      if (objectHeader.integer() != id || objectHeader.integer() != entry.generation || !objectHeader.take("obj")) {
        fail(ErrorCode::INVALID, "Invalid PDF xref object locator");
      }
    }

    return true;
  }

  Value classicIndex(Lexer &xref) {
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

        if (!entries.emplace(first + index, Entry{offset, generation, state == "n"}).second) {
          fail(ErrorCode::UNSUPPORTED, "Overlapping PDF xref sections require a compatible engine");
        }
      }
    }

    auto trailer = xref.parse();

    if (trailer.kind != Kind::DICTIONARY) {
      fail(ErrorCode::INVALID, "Missing PDF trailer dictionary");
    }

    if (forwardOffsets) {
      if (linearizedIndex(trailer)) {
        fail(ErrorCode::UNSUPPORTED, "Linearized PDF requires a compatible engine");
      }

      fail(ErrorCode::INVALID, "Invalid PDF xref offset or generation");
    }

    keys(trailer.dictionary, {"Size", "Root", "Info", "ID"});

    return trailer;
  }

  Value streamIndex(Lexer &xref, std::size_t start) {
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
    readXref(resources(), object, xrefOffset, entries);
    const auto self = entries.find(id);
    if (self == entries.end() || !self->second.active || self->second.packed || self->second.generation != 0 ||
        self->second.offset != xrefOffset)
      fail(ErrorCode::INVALID, "Missing xref self entry");
    // Its data lies beyond the regular object area. Keep a marked stream so
    // references to it cannot be interpreted as a second catalog dictionary.
    Object marker;
    marker.stream = true;
    objects.emplace(id, std::move(marker));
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

  const Object &object(Ref reference) {
    budget.charge();
    const auto found = entries.find(reference.object);

    if (found == entries.end() || !found->second.active || found->second.generation != reference.generation) {
      fail(ErrorCode::INVALID, "Missing PDF indirect object");
    }

    if (const auto parsed = objects.find(reference.object); parsed != objects.end()) {
      return parsed->second;
    }

    if (found->second.packed)
      fail(ErrorCode::UNSUPPORTED, "Stream length needs a packed object before index completion");
    if (reading.size() >= data.limits.maxDepth)
      fail(ErrorCode::LIMIT, "PDF indirect length depth limit");
    if (!reading.insert(reference).second)
      fail(ErrorCode::INVALID, "Recursive PDF stream length");
    Lexer lexer(source.substr(0, xrefOffset), budget, found->second.offset);

    if (lexer.integer() != reference.object || lexer.integer() != reference.generation || !lexer.take("obj")) {
      fail(ErrorCode::INVALID, "PDF xref does not point to the named object");
    }

    Object parsed;
    parsed.value = lexer.parse();
    lexer.skip();

    if (lexer.take("stream")) {
      readStream(lexer, parsed, xrefOffset, true);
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
                                                           "Rotate", "Resources"}
                 : std::initializer_list<std::string_view>{"Type", "Parent", "MediaBox", "CropBox", "Rotate",
                                                           "Resources", "Contents"});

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
    data.programs.push_back(
      compilePage(resources(), contents, inherited.resources ? dictionary(*inherited.resources) : empty, crop, fonts));
  }

  Resources resources() {
    return {budget, inflate, data.bytes,
            [this](const Value &v) -> const Value & {
              return resolve(v);
            },
            [this](const Value &v) -> const Object & {
              return stream(v);
            }};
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
        const auto &target = resolve(*destination);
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

  if (bytes.size() > limits.maxFileBytes) {
    fail(ErrorCode::LIMIT, "PDF source exceeds its byte limit");
  }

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
} // namespace reader_pdf
