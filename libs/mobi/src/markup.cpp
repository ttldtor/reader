// Copyright (c) 2026 ttldtor.
// Copyright (c) 2022 John Factotum.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// Adapted portions: see ../NOTICE.md and ../licenses/foliate-js-LICENSE.txt.

#include "detail.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <iterator>
#include <optional>
#include <set>

namespace mobi::detail {
namespace {
constexpr std::array<std::uint16_t, 32> CP1252{0x20ac, 0x0081, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
                                               0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008d, 0x017d, 0x008f,
                                               0x0090, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
                                               0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x009d, 0x017e, 0x0178};

std::string_view view(std::span<const std::uint8_t> bytes) {
  return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

char lower(char value) {
  return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : value;
}

std::string lowercase(std::string_view value) {
  std::string result(value);

  std::ranges::transform(result, result.begin(), lower);

  return result;
}

bool space(char value) {
  return value == ' ' || value == '\t' || value == '\r' || value == '\n' || value == '\f';
}

void appendUtf8(std::string &result, std::uint32_t value, Budget &budget) {
  const std::size_t count = value < 0x80 ? 1 : value < 0x800 ? 2 : value < 0x10000 ? 3 : 4;

  budget.addExpanded(count);

  if (count == 1) {
    result.push_back(static_cast<char>(value));
  } else {
    result.push_back(static_cast<char>((count == 2 ? 0xc0 : count == 3 ? 0xe0 : 0xf0) | (value >> ((count - 1) * 6))));

    for (std::size_t index = count - 1; index > 0; --index) {
      result.push_back(static_cast<char>(0x80 | ((value >> ((index - 1) * 6)) & 0x3f)));
    }
  }
}

struct Attribute {
  std::size_t start{}, end{}, valueStart{}, valueEnd{};
  std::string name;
};

struct Token {
  std::size_t start{}, end{};
  std::string name;
  std::vector<Attribute> attributes;
  bool closing{};
  bool complete{};
};

struct LegacyLinkAttributes {
  const Attribute *filepos{};
  std::size_t fileposCount{}, hrefCount{};

  bool ambiguous() const {
    return fileposCount > 1 || hrefCount > 1;
  }
};

LegacyLinkAttributes legacyLinkAttributes(const Token &token, Budget &budget) {
  LegacyLinkAttributes result;

  for (const auto &attribute : token.attributes) {
    budget.addWork();

    if (attribute.name == "filepos") {
      result.filepos = &attribute;
      ++result.fileposCount;
    } else if (attribute.name == "href") {
      ++result.hrefCount;
    }
  }

  return result;
}

// Textual destinations are optional presentation metadata. Reject an unusable
// destination without weakening the strict numeric parser used by structural data.
std::optional<std::size_t> optionalFilepos(std::string_view value, std::string_view text, std::uint32_t encoding) {
  if (value.empty()) {
    return {};
  }

  std::size_t position{};
  const auto converted = std::from_chars(value.data(), value.data() + value.size(), position);

  if (converted.ec != std::errc{} || converted.ptr != value.data() + value.size() || position > text.size()) {
    return {};
  }

  if (encoding == 65001 && position < text.size() && (static_cast<unsigned char>(text[position]) & 0xc0) == 0x80) {
    return {};
  }

  return position;
}

// This bounded lexer locates attribute values; it does not repair or reserialize HTML.
// Comments, quoted '>' bytes and raw script/style text must remain opaque.
std::vector<Token> tokens(std::string_view text, Budget &budget) {
  std::vector<Token> result;
  std::size_t offset = 0;
  std::string raw;

  while (offset < text.size()) {
    budget.addWork();

    if (!raw.empty()) {
      if (raw == "plaintext") {
        break;
      }

      if (text[offset] != '<' || offset + 2 + raw.size() > text.size() || text[offset + 1] != '/' ||
          lowercase(text.substr(offset + 2, raw.size())) != raw ||
          (offset + 2 + raw.size() < text.size() && !space(text[offset + 2 + raw.size()]) &&
           text[offset + 2 + raw.size()] != '>')) {
        ++offset;

        continue;
      }

      raw.clear();
    }

    if (text[offset] != '<') {
      ++offset;

      continue;
    }

    Token token;

    token.start = offset++;

    const bool comment = text.substr(token.start, 4) == "<!--";
    const bool cdata = text.substr(token.start, 9) == "<![CDATA[";

    if (comment || cdata) {
      const auto end = text.find(comment ? "-->" : "]]>", token.start + (comment ? 4 : 9));

      token.end = end == std::string_view::npos ? text.size() : end + 3;
      budget.addWork(token.end - offset);
      offset = token.end;
      result.push_back(std::move(token));

      continue;
    }

    if (offset < text.size() && text[offset] == '/') {
      token.closing = true;
      ++offset;
    }

    const auto nameStart = offset;

    while (offset < text.size() && !space(text[offset]) && text[offset] != '/' && text[offset] != '>') {
      ++offset;
    }

    token.name = lowercase(text.substr(nameStart, offset - nameStart));

    while (offset < text.size() && text[offset] != '>') {
      if (space(text[offset]) || text[offset] == '/') {
        ++offset;

        continue;
      }

      Attribute attribute;

      attribute.start = offset;

      while (offset < text.size() && !space(text[offset]) && text[offset] != '=' && text[offset] != '>' &&
             text[offset] != '/') {
        ++offset;
      }

      attribute.name = lowercase(text.substr(attribute.start, offset - attribute.start));

      if (offset == attribute.start) {
        ++offset;

        continue;
      }

      while (offset < text.size() && space(text[offset])) {
        ++offset;
      }

      if (offset < text.size() && text[offset] == '=') {
        ++offset;

        while (offset < text.size() && space(text[offset])) {
          ++offset;
        }

        const char quote = offset < text.size() && (text[offset] == '\'' || text[offset] == '"') ? text[offset++] : 0;

        attribute.valueStart = offset;

        while (offset < text.size() && (quote ? text[offset] != quote : !space(text[offset]) && text[offset] != '>')) {
          ++offset;
        }

        attribute.valueEnd = offset;

        if (quote && offset < text.size()) {
          ++offset;
        }
      } else {
        attribute.valueStart = attribute.valueEnd = offset;
      }

      attribute.end = offset;
      token.attributes.push_back(std::move(attribute));
    }

    if (offset < text.size()) {
      ++offset;
      token.complete = true;
    }

    token.end = offset;
    budget.addWork(token.end - token.start);

    if (!token.closing && rawTextElement(token.name)) {
      raw = token.name;
    }

    result.push_back(std::move(token));
  }

  return result;
}

std::size_t number(std::string_view value, unsigned base = 10) {
  std::size_t result = 0;

  if (value.empty()) {
    throw Error(ErrorCode::INVALID_DATA, "Empty MOBI numeric reference");
  }

  const auto converted = std::from_chars(value.data(), value.data() + value.size(), result, base);

  if (converted.ec != std::errc{} || converted.ptr != value.data() + value.size()) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid MOBI numeric reference");
  }

  return result;
}

std::string escapeAttribute(std::string_view value) {
  std::string result;

  for (const auto byte : value) {
    switch (byte) {
    case '&':
      result += "&amp;";

      break;
    case '"':
      result += "&quot;";

      break;
    case '\'':
      result += "&#39;";

      break;
    case '<':
      result += "&lt;";

      break;
    case '>':
      result += "&gt;";

      break;
    default:
      result += byte;

      break;
    }
  }

  return result;
}

std::string collisionId(std::string_view value, Budget &budget) {
  // Generated IDs contain ASCII only. Decode the ASCII entities that can alias
  // them, retaining all other spelling without implementing a browser entity table.
  constexpr std::array<std::pair<std::string_view, char>, 8> entities{{{"amp;", '&'},
                                                                       {"apos;", '\''},
                                                                       {"quot;", '"'},
                                                                       {"lt;", '<'},
                                                                       {"gt;", '>'},
                                                                       {"colon;", ':'},
                                                                       {"period;", '.'},
                                                                       {"lowbar;", '_'}}};
  std::string result;

  budget.addWork(value.size());
  budget.addMetadata(value.size());
  result.reserve(value.size());

  for (std::size_t offset = 0; offset < value.size();) {
    const auto start = offset;

    if (value[offset] == '&' && offset + 1 < value.size() && value[offset + 1] == '#') {
      auto position = offset + 2;

      unsigned base = 10;

      if (position < value.size() && (value[position] == 'x' || value[position] == 'X')) {
        base = 16;
        ++position;
      }

      const auto digits = position;
      std::uint32_t code = 0;
      bool overflow = false;

      while (position < value.size()) {
        const auto byte = lower(value[position]);

        const unsigned digit = byte >= '0' && byte <= '9'   ? static_cast<unsigned>(byte - '0')
                               : byte >= 'a' && byte <= 'f' ? static_cast<unsigned>(byte - 'a' + 10)
                                                            : base;

        if (digit >= base) {
          break;
        }

        if (code > (0x10ffffu - digit) / base) {
          overflow = true;
        } else if (!overflow) {
          code = code * base + digit;
        }

        ++position;
      }

      if (position != digits) {
        if (position < value.size() && value[position] == ';') {
          ++position;
        }

        if (!overflow && code > 0 && code < 0x80) {
          result.push_back(static_cast<char>(code));
        } else {
          result.append(value.substr(start, position - start));
        }

        offset = position;

        continue;
      }
    }

    if (value[offset] == '&') {
      for (const auto &[name, decoded] : entities) {
        if (value.substr(offset + 1).starts_with(name)) {
          result.push_back(decoded);
          offset += name.size() + 1;

          break;
        }
      }
    }

    if (offset == start) {
      result.push_back(value[offset++]);
    }
  }

  return result;
}

bool safeId(std::string_view id) {
  return !id.empty() && std::ranges::all_of(id, [](char byte) {
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
           byte == '-' || byte == '_' || byte == '.' || byte == ':';
  });
}

struct EntityRange {
  std::size_t begin{}, end{};
};

std::vector<EntityRange> entityRanges(std::string_view text, Budget &budget) {
  std::vector<EntityRange> result;
  auto begin = std::string_view::npos;

  // Index potential character references once. Anchor lookups must not scan
  // the entire preceding chapter for each filepos or Kindle position target.
  for (std::size_t offset = 0; offset < text.size(); ++offset) {
    budget.addWork();

    const auto byte = text[offset];

    if (byte == '&') {
      begin = offset;
    } else if (byte == ';') {
      if (begin != std::string_view::npos) {
        budget.addMetadata(sizeof(EntityRange));
        result.push_back({begin, offset});
      }

      begin = std::string_view::npos;
    } else if (space(byte) || byte == '<' || byte == '>') {
      begin = std::string_view::npos;
    }
  }

  return result;
}

std::size_t anchorPosition(std::string_view text, std::size_t offset, const std::vector<Token> &markup,
                           const std::vector<EntityRange> &entities, std::uint32_t encoding, Budget &budget) {
  if (offset > text.size()) {
    throw Error(ErrorCode::INVALID_DATA, "MOBI anchor exceeds section extent");
  }

  if (encoding == 65001 && offset < text.size() && (static_cast<unsigned char>(text[offset]) & 0xc0) == 0x80) {
    throw Error(ErrorCode::INVALID_DATA, "MOBI anchor splits a UTF-8 sequence");
  }

  // A body-level anchor before the XML declaration/head would change HTML
  // tree construction and expose metadata as visible text. Document-start/head
  // positions therefore resolve to the beginning of the explicit body content.
  for (const auto &token : markup) {
    budget.addWork();

    if (!token.closing && token.complete && token.name == "body") {
      if (offset < token.end) {
        return token.end;
      }

      break;
    }
  }

  std::size_t rawStart = std::string_view::npos;

  for (const auto &token : markup) {
    budget.addWork();

    if (offset < token.start) {
      break;
    }

    if (offset >= token.start && offset < token.end) {
      return rawStart == std::string_view::npos ? token.start : rawStart;
    }

    if (!token.closing && rawTextElement(token.name)) {
      rawStart = token.start;
    } else if (token.closing && rawTextElement(token.name)) {
      rawStart = std::string_view::npos;
    }
  }

  if (rawStart != std::string_view::npos) {
    return rawStart;
  }

  // A target in an entity is moved before '&', preserving the entity spelling.
  const auto after =
    std::upper_bound(entities.begin(), entities.end(), offset, [&budget](std::size_t value, const EntityRange &range) {
      budget.addWork();

      return value < range.begin;
    });

  if (after != entities.begin()) {
    const auto &entity = *std::prev(after);

    if (entity.begin < offset && offset <= entity.end) {
      return entity.begin;
    }
  }

  return offset;
}

struct ResourceType {
  std::string_view extension, media;
};

ResourceType resourceType(std::span<const std::uint8_t> bytes) {
  const auto text = view(bytes);

  if (text.starts_with("\x89PNG\r\n\x1a\n"))
    return {"png", "image/png"};
  if (bytes.size() >= 3 && bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff)
    return {"jpg", "image/jpeg"};
  if (text.starts_with("GIF87a") || text.starts_with("GIF89a"))
    return {"gif", "image/gif"};
  if (text.starts_with("BM"))
    return {"bmp", "image/bmp"};
  if (text.starts_with("RIFF") && text.size() >= 12 && text.substr(8, 4) == "WEBP")
    return {"webp", "image/webp"};
  if (text.starts_with("OTTO"))
    return {"otf", "font/otf"};
  if (bytes.size() >= 4 && u32(bytes, 0) == 0x00010000)
    return {"ttf", "font/ttf"};
  if (text.starts_with("wOFF"))
    return {"woff", "font/woff"};
  if (text.starts_with("wOF2"))
    return {"woff2", "font/woff2"};
  if (text.starts_with("FONT"))
    return {"font", "application/octet-stream"};
  if (text.starts_with("<svg") || (text.starts_with("<?xml") && text.find("<svg") < 1024))
    return {"svg", "image/svg+xml"};

  return {"bin", "application/octet-stream"};
}

bool structural(std::span<const std::uint8_t> bytes) {
  constexpr std::array<std::string_view, 16> signatures{"INDX", "HUFF", "CDIC", "FDST",        "FLIS",     "FCIS",
                                                        "DATP", "SRCS", "RESC", "EXTH",        "BOUNDARY", "CMET",
                                                        "PAGE", "GESW", "CONT", "\xe9\x8e\r\n"};

  const auto text = view(bytes);

  return std::ranges::any_of(signatures, [text](auto magic) {
    return text.starts_with(magic);
  });
}

std::map<std::size_t, std::string> readResources(Context &context, Book &book) {
  std::map<std::size_t, std::string> paths;

  if (context.resourceStart == NO_RECORD) {
    return paths;
  }

  if (context.resourceStart >= context.records.size()) {
    throw Error(ErrorCode::INVALID_DATA, "MOBI resource start exceeds record table");
  }

  // CNCX records have no magic. Exclude the complete declared structural index
  // groups so their strings cannot accidentally become binary book resources.
  std::set<std::size_t> indexRecords;
  const std::array fields =
    context.version >= 8 ? std::array{244u, 248u, 252u, 260u} : std::array{244u, 244u, 244u, 244u};

  for (const auto field : fields) {
    const auto relative = context.field(field);

    if (relative == NO_RECORD || indexRecords.contains(checkedAdd(context.baseRecord, relative))) {
      continue;
    }

    const auto header = context.record(relative);

    if (!view(header).starts_with("INDX")) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid MOBI structural index header");
    }

    const auto count = checkedAdd(u32(header, 24), u32(header, 52));

    context.record(checkedAdd(relative, count));
    context.budget.addWork(checkedAdd(count, 1));

    for (std::size_t index = 0; index <= count; ++index) {
      indexRecords.insert(checkedAdd(context.baseRecord, checkedAdd(relative, index)));
    }
  }

  for (std::size_t index = context.resourceStart; index < context.records.size(); ++index) {
    context.budget.addWork();

    if (indexRecords.contains(index)) {
      continue;
    }

    if (context.baseRecord != 0 && index >= context.baseRecord &&
        index <= checkedAdd(context.baseRecord, context.textRecords)) {
      continue;
    }

    const auto bytes = context.absoluteRecord(index);

    if (bytes.empty() || structural(bytes)) {
      continue;
    }

    if (book.resources.size() >= context.budget.limits.maxResources ||
        bytes.size() > context.budget.limits.maxResourceBytes) {
      throw Error(ErrorCode::LIMIT_EXCEEDED, "MOBI resource limit exceeded");
    }

    context.budget.addExpanded(bytes.size());
    context.budget.addWork(bytes.size());

    const auto type = resourceType(bytes);
    const auto resourceIndex = index - context.resourceStart + 1;
    auto path = "resources/" + std::to_string(resourceIndex) + "." + std::string(type.extension);

    Resource resource;

    resource.id = path;
    resource.mediaType = type.media;
    resource.bytes.assign(bytes.begin(), bytes.end());
    paths.emplace(resourceIndex, std::move(path));
    book.resources.push_back(std::move(resource));
  }

  return paths;
}

struct Edit {
  std::size_t start{}, end{};
  std::string replacement;
};

std::set<std::string> collectAuthoredIds(std::string_view text, const std::vector<Token> &markup, Budget &budget) {
  std::set<std::string> result;

  for (const auto &token : markup) {
    for (const auto &attribute : token.attributes) {
      if (attribute.name == "id" || attribute.name == "name") {
        result.emplace(
          collisionId(text.substr(attribute.valueStart, attribute.valueEnd - attribute.valueStart), budget));
      }
    }
  }

  return result;
}

void avoidAnchorCollisions(Context &context, Draft &draft) {
  std::map<std::string, std::string> renamedTargets;

  for (auto &section : draft.sections) {
    if (section.anchors.empty()) {
      continue;
    }

    const auto text = view(section.bytes);
    const auto markup = tokens(text, context.budget);
    auto occupied = collectAuthoredIds(text, markup, context.budget);
    std::set<std::string> generated;

    // Reserve all original generated names before choosing suffixes; a renamed
    // target must not take a later generated anchor's original name.
    for (const auto &anchor : section.anchors) {
      if (!safeId(anchor.id) || !generated.insert(anchor.id).second) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid or duplicate generated MOBI anchor ID");
      }
    }

    for (auto &anchor : section.anchors) {
      if (!occupied.contains(anchor.id)) {
        occupied.insert(anchor.id);

        continue;
      }

      const auto original = anchor.id;

      do {
        context.budget.addWork(anchor.id.size());
        anchor.id += '-';
      } while (occupied.contains(anchor.id) || generated.contains(anchor.id));

      context.budget.addMetadata(anchor.id.size());
      occupied.insert(anchor.id);

      const auto leaf = section.id.substr(section.id.rfind('/') + 1);

      for (const auto &prefix : {section.id, leaf, "../" + section.id}) {
        auto from = prefix + '#' + original;
        auto to = prefix + '#' + anchor.id;

        context.budget.addMetadata(checkedAdd(from.size(), to.size()));
        renamedTargets.emplace(std::move(from), std::move(to));
      }
    }
  }

  for (auto &link : draft.links) {
    if (const auto found = renamedTargets.find(link.to); found != renamedTargets.end()) {
      if (found->second.size() > link.to.size()) {
        context.budget.addMetadata(found->second.size() - link.to.size());
      }

      link.to = found->second;
    }
  }

  for (auto &item : draft.navigation) {
    if (const auto found = renamedTargets.find(item.target); found != renamedTargets.end()) {
      if (found->second.size() > item.target.size()) {
        context.budget.addMetadata(found->second.size() - item.target.size());
      }

      item.target = found->second;
    }
  }
}

using Rewrites = std::map<std::string_view, std::string_view>;

Rewrites linkRewrites(Context &context, const Draft &draft) {
  Rewrites result;

  for (const auto &link : draft.links) {
    context.budget.addWork(checkedAdd(link.from.size(), link.to.size()));

    const auto [found, inserted] = result.emplace(link.from, link.to);

    if (!inserted && found->second != link.to) {
      throw Error(ErrorCode::INVALID_DATA, "Conflicting MOBI URI rewrites");
    }
  }

  return result;
}

bool uriAttribute(std::string_view name) {
  constexpr std::array<std::string_view, 6> NAMES{"src", "href", "poster", "background", "xlink:href", "data"};

  return std::ranges::find(NAMES, name) != NAMES.end();
}

std::string rewriteSection(Context &context, const RawSection &section, const Rewrites &rewrites,
                           const std::map<std::size_t, std::string> &resources) {
  const auto text = view(section.bytes);
  const auto markup = tokens(text, context.budget);
  std::vector<Edit> edits;
  const auto entities = entityRanges(text, context.budget);

  auto authoredIds = collectAuthoredIds(text, markup, context.budget);

  for (const auto &anchor : section.anchors) {
    context.budget.addWork();

    if (!safeId(anchor.id) || authoredIds.contains(anchor.id)) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid or colliding generated MOBI anchor ID");
    }

    authoredIds.insert(anchor.id);

    const auto position = anchorPosition(text, anchor.offset, markup, entities, context.encoding, context.budget);

    constexpr std::string_view OPEN = "<span id=\"";
    constexpr std::string_view CLOSE = "\"></span>";

    context.budget.addExpanded(checkedAdd(checkedAdd(OPEN.size(), anchor.id.size()), CLOSE.size()));
    edits.push_back({position, position, std::string(OPEN) + anchor.id + std::string(CLOSE)});
  }

  for (const auto &token : markup) {
    const bool legacyImage = token.name == "img" && std::ranges::any_of(token.attributes, [](const auto &attribute) {
                               return attribute.name == "recindex";
                             });

    const auto legacyLink = legacyLinkAttributes(token, context.budget);
    std::string_view legacyTarget;

    if (legacyLink.filepos && !legacyLink.ambiguous()) {
      const auto &attribute = *legacyLink.filepos;
      const auto value = text.substr(attribute.valueStart, attribute.valueEnd - attribute.valueStart);

      context.budget.addWork(value.size());

      if (optionalFilepos(value, text, context.encoding)) {
        const auto source = "filepos:" + std::string(value);
        const auto found = rewrites.find(source);

        if (found != rewrites.end()) {
          legacyTarget = found->second;
        }
      }
    }

    // One valid filepos wins over href. Ambiguous legacy destinations are
    // inactive; an unusable single filepos retains one authored href fallback.
    const bool suppressHref = legacyLink.filepos && (legacyLink.ambiguous() || !legacyTarget.empty());

    for (const auto &attribute : token.attributes) {
      context.budget.addWork();

      if ((legacyImage && attribute.name == "src") || (suppressHref && attribute.name == "href")) {
        edits.push_back({attribute.start, attribute.end, {}});

        continue;
      }

      const auto value = text.substr(attribute.valueStart, attribute.valueEnd - attribute.valueStart);
      std::string replacement;
      auto name = attribute.name;
      std::optional<std::size_t> resource;

      if (token.name == "img" && name == "recindex") {
        resource = number(value);
        name = "src";
      } else if (uriAttribute(name) && lowercase(value.substr(0, 13)) == "kindle:embed:") {
        const auto end = value.find('?');

        resource = number(value.substr(13, end == std::string_view::npos ? end : end - 13), 32);
      } else if (name == "filepos") {
        if (legacyTarget.empty()) {
          edits.push_back({attribute.start, attribute.end, {}});

          continue;
        }

        replacement = legacyTarget;
        name = "href";
      } else if (uriAttribute(name)) {
        const auto found = rewrites.find(value);

        if (found != rewrites.end()) {
          replacement = found->second;
        }
      }

      if (resource) {
        const auto found = resources.find(*resource);

        if (found == resources.end()) {
          throw Error(ErrorCode::INVALID_DATA, "MOBI link references a missing resource");
        }

        replacement = "../" + found->second;
      }

      if (!replacement.empty()) {
        auto escaped = escapeAttribute(replacement);

        context.budget.addWork(escaped.size());
        context.budget.addExpanded(checkedAdd(name.size(), checkedAdd(escaped.size(), 3)));
        edits.push_back({attribute.start, attribute.end, name + "=\"" + escaped + "\""});
      }
    }
  }

  std::ranges::stable_sort(edits, {}, &Edit::start);
  std::string encoded;
  std::size_t offset = 0;

  for (const auto &edit : edits) {
    if (edit.start < offset) {
      throw Error(ErrorCode::INVALID_DATA, "Overlapping MOBI markup edits");
    }

    encoded.append(text.substr(offset, edit.start - offset));
    encoded += edit.replacement;
    offset = edit.end;
  }

  encoded.append(text.substr(offset));

  return decodeText(std::span(reinterpret_cast<const std::uint8_t *>(encoded.data()), encoded.size()), context.encoding,
                    context.budget);
}
} // namespace

std::string decodeText(std::span<const std::uint8_t> bytes, std::uint32_t encoding, Budget &budget) {
  std::string result;

  if (encoding != 65001 && encoding != 1252) {
    throw Error(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported MOBI text encoding");
  }

  budget.addWork(bytes.size());

  for (std::size_t offset = 0; offset < bytes.size();) {
    const auto first = bytes[offset++];
    std::uint32_t value = first;

    if (encoding == 1252) {
      if (first >= 0x80 && first <= 0x9f) {
        value = CP1252[first - 0x80];
      }
    } else if (first >= 0x80) {
      const unsigned length = first >= 0xc2 && first <= 0xdf   ? 2
                              : first >= 0xe0 && first <= 0xef ? 3
                              : first >= 0xf0 && first <= 0xf4 ? 4
                                                               : 0;

      if (length == 0 || length - 1 > bytes.size() - offset) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid UTF-8 in MOBI text");
      }

      value = first & (0x7f >> length);

      for (unsigned index = 1; index < length; ++index) {
        const auto continuation = bytes[offset++];

        if ((continuation & 0xc0) != 0x80) {
          throw Error(ErrorCode::INVALID_DATA, "Invalid UTF-8 continuation in MOBI text");
        }

        value = (value << 6) | (continuation & 0x3f);
      }

      if ((length == 2 && value < 0x80) || (length == 3 && value < 0x800) || (length == 4 && value < 0x10000) ||
          value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid UTF-8 scalar in MOBI text");
      }
    }

    appendUtf8(result, value, budget);
  }

  return result;
}

Draft readLegacy(Context &context) {
  Draft result;
  RawSection section;

  section.id = sectionId(0);
  section.bytes = std::move(context.text);

  const auto text = view(section.bytes);
  const auto markup = tokens(text, context.budget);
  const auto entities = entityRanges(text, context.budget);
  auto ids = collectAuthoredIds(text, markup, context.budget);
  std::map<std::size_t, std::string> anchors;

  const auto anchorFor = [&](std::size_t position) -> const std::string & {
    auto found = anchors.find(position);

    if (found == anchors.end()) {
      // Validate before retaining navigation or normalizing filepos references.
      anchorPosition(text, position, markup, entities, context.encoding, context.budget);

      auto id = "mobi-filepos-" + std::to_string(position);

      while (ids.contains(id)) {
        context.budget.addWork(id.size());
        id += '-';
      }

      context.budget.addMetadata(checkedAdd(id.size(), sizeof(RawAnchor)));
      ids.insert(id);
      found = anchors.emplace(position, std::move(id)).first;
      section.anchors.push_back({position, found->second});
    }

    return found->second;
  };

  for (const auto &token : markup) {
    const auto legacyLink = legacyLinkAttributes(token, context.budget);

    if (!legacyLink.filepos || legacyLink.ambiguous()) {
      continue;
    }

    const auto &attribute = *legacyLink.filepos;
    const auto value = text.substr(attribute.valueStart, attribute.valueEnd - attribute.valueStart);

    context.budget.addWork(value.size());

    const auto position = optionalFilepos(value, text, context.encoding);

    if (!position) {
      continue;
    }

    const auto &id = anchorFor(*position);
    auto source = "filepos:" + std::string(value);
    auto target = "1.xhtml#" + id;

    context.budget.addMetadata(checkedAdd(source.size(), target.size()));
    result.links.push_back({std::move(source), std::move(target)});
  }

  const auto ncxRecord = context.field(244);

  if (ncxRecord != NO_RECORD) {
    const auto ncx = readIndex(context, ncxRecord);
    const auto tag = [](const IndexEntry &entry, std::uint32_t key, std::uint32_t fallback = NO_RECORD) {
      const auto found = entry.tags.find(key);

      if (found == entry.tags.end()) {
        return fallback;
      }

      if (found->second.size() != 1) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid MOBI6 navigation tag cardinality");
      }

      return found->second.front();
    };

    for (std::size_t index = 0; index < ncx.entries.size(); ++index) {
      const auto &entry = ncx.entries[index];
      const auto offset = tag(entry, 1);
      const auto label = ncx.strings.find(tag(entry, 3));

      if (offset == NO_RECORD || label == ncx.strings.end()) {
        throw Error(ErrorCode::INVALID_DATA, "Missing MOBI6 navigation position or label");
      }

      std::size_t depth = 0;
      auto parent = tag(entry, 21);

      if (!entry.tags.contains(21)) {
        depth = tag(entry, 4, 0);
      }

      while (parent != NO_RECORD) {
        context.budget.addWork();

        if (parent >= ncx.entries.size() || parent == index || depth >= ncx.entries.size()) {
          throw Error(ErrorCode::INVALID_DATA, "Cyclic or invalid MOBI6 navigation ancestry");
        }

        ++depth;

        if (depth >= context.budget.limits.maxRecursionDepth) {
          throw Error(ErrorCode::LIMIT_EXCEEDED, "MOBI6 navigation depth limit exceeded");
        }

        parent = tag(ncx.entries[parent], 21);
      }

      if (depth >= context.budget.limits.maxRecursionDepth || depth > std::numeric_limits<unsigned>::max()) {
        throw Error(ErrorCode::LIMIT_EXCEEDED, "MOBI6 navigation depth limit exceeded");
      }

      auto target = section.id + '#' + anchorFor(offset);

      context.budget.addMetadata(checkedAdd(sizeof(NavigationEntry), checkedAdd(label->second.size(), target.size())));
      result.navigation.push_back({label->second, std::move(target), static_cast<unsigned>(depth)});
    }
  }

  result.sections.push_back(std::move(section));

  return result;
}

Book finalize(Context &context, Draft draft, Book book) {
  if (draft.sections.empty()) {
    throw Error(ErrorCode::INVALID_DATA, "MOBI book has no content sections");
  }

  if (draft.sections.size() > context.budget.limits.maxSections) {
    throw Error(ErrorCode::LIMIT_EXCEEDED, "MOBI section limit exceeded");
  }

  avoidAnchorCollisions(context, draft);

  const auto rewrites = linkRewrites(context, draft);
  const auto resources = readResources(context, book);
  std::set<std::string> sectionIds;

  for (std::size_t index = 0; index < draft.sections.size(); ++index) {
    const auto &raw = draft.sections[index];

    if (raw.id != sectionId(index) || !sectionIds.insert(raw.id).second) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid MOBI section ID");
    }

    auto html = rewriteSection(context, raw, rewrites, resources);

    book.sections.push_back({raw.id, std::move(html)});
  }

  for (const auto &entry : draft.navigation) {
    if (entry.depth >= context.budget.limits.maxRecursionDepth) {
      throw Error(ErrorCode::LIMIT_EXCEEDED, "MOBI navigation depth limit exceeded");
    }

    const auto fragment = entry.target.find('#');

    if (!sectionIds.contains(entry.target.substr(0, fragment))) {
      throw Error(ErrorCode::INVALID_DATA, "MOBI navigation references a missing section");
    }
  }

  book.navigation = std::move(draft.navigation);

  return book;
}
} // namespace mobi::detail
