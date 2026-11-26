// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "chm/chm_archive.hpp"
#include "internal.hpp"
#include "markup_node.hpp"
#include "plain_text.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>

namespace reader::formats {
namespace {
using Data = std::span<const std::uint8_t>;
using HtmlDocument = std::unique_ptr<lxb_html_document_t, decltype(&lxb_html_document_destroy)>;
constexpr unsigned MAX_TOC_DEPTH = 256;
constexpr std::size_t NO_PARENT = static_cast<std::size_t>(-1);

[[noreturn]] void failChm(std::string_view message, ErrorCode code = ErrorCode::INVALID_DOCUMENT) {
  throw ReaderError(code, "CHM: " + std::string(message));
}

struct BookBudget {
  const Limits &limits;
  std::size_t expanded{};
  std::size_t remaining;
  std::size_t retainedRemaining;

  explicit BookBudget(const Limits &limits)
      : limits(limits), remaining(limits.maxChmWorkUnits), retainedRemaining(limits.maxExpandedBytes) {
  }

  void spend(std::size_t bytes = 1) {
    if (bytes > remaining) {
      failChm("book processing work exceeds the configured limit", ErrorCode::LIMIT_EXCEEDED);
    }

    remaining -= bytes;
  }

  void retain(std::size_t bytes) {
    if (bytes > retainedRemaining) {
      failChm("retained book content exceeds the expanded-content limit", ErrorCode::LIMIT_EXCEEDED);
    }

    retainedRemaining -= bytes;
  }

  void reserve(std::size_t bytes) {
    if (bytes > limits.maxExpandedBytes - expanded) {
      failChm("decoded book content exceeds the expanded-content limit", ErrorCode::LIMIT_EXCEEDED);
    }

    expanded += bytes;
  }
};

std::string asciiLower(std::string_view value) {
  std::string result(value);

  for (auto &byte : result) {
    if (byte >= 'A' && byte <= 'Z') {
      byte = static_cast<char>(byte + ('a' - 'A'));
    }
  }

  return result;
}

bool whitespace(unsigned char value) {
  return value == ' ' || value == '\t' || value == '\r' || value == '\n' || value == '\f';
}

std::string_view trimmed(std::string_view value) {
  while (!value.empty() && whitespace(static_cast<unsigned char>(value.front()))) {
    value.remove_prefix(1);
  }

  while (!value.empty() && whitespace(static_cast<unsigned char>(value.back()))) {
    value.remove_suffix(1);
  }

  return value;
}

std::uint16_t shortAt(Data bytes, std::size_t offset) {
  if (offset > bytes.size() || bytes.size() - offset < 2) {
    failChm("truncated metadata record");
  }

  return static_cast<std::uint16_t>(bytes[offset] | (static_cast<unsigned>(bytes[offset + 1]) << 8));
}

std::uint32_t longAt(Data bytes, std::size_t offset) {
  return shortAt(bytes, offset) | (static_cast<std::uint32_t>(shortAt(bytes, offset + 2)) << 16);
}

bool htmlPage(std::string_view name) {
  const auto lower = asciiLower(name);

  return lower.ends_with(".htm") || lower.ends_with(".html") || lower.ends_with(".xhtml") || lower.ends_with(".shtml");
}

HtmlDocument parseHtml(Data bytes) {
  HtmlDocument document(lxb_html_document_create(), lxb_html_document_destroy);

  if (!document) {
    throw std::bad_alloc{};
  }

  const auto status = lxb_html_document_parse(document.get(), bytes.data(), bytes.size());

  if (status == LXB_STATUS_ERROR_MEMORY_ALLOCATION) {
    throw std::bad_alloc{};
  }

  if (status != LXB_STATUS_OK) {
    failChm("HTML parser failed");
  }

  return document;
}

template <class Callback> void walk(MarkupNode node, Callback &callback, unsigned depth = 0) {
  requireSize(depth, MAX_TOC_DEPTH, "CHM metadata DOM nesting");
  callback(node);

  for (auto child = node.firstChild(); child; child = child.nextSibling()) {
    walk(child, callback, depth + 1);
  }
}

TextEncoding namedEncoding(std::string_view name) {
  const auto normalized = asciiLower(trimmed(name));

  if (normalized == "utf-8" || normalized == "utf8") {
    return TextEncoding::UTF8;
  }

  if (normalized == "utf-16" || normalized == "utf-16le") {
    return TextEncoding::UTF16_LE;
  }

  if (normalized == "utf-16be") {
    return TextEncoding::UTF16_BE;
  }

  if (normalized == "windows-1251" || normalized == "cp1251" || normalized == "x-cp1251") {
    return TextEncoding::WINDOWS_1251;
  }

  if (normalized == "windows-1252" || normalized == "cp1252" || normalized == "iso-8859-1" || normalized == "latin1" ||
      normalized == "us-ascii" || normalized == "ascii") {
    return TextEncoding::WINDOWS_1252;
  }

  failChm("unsupported declared text encoding: " + normalized, ErrorCode::UNSUPPORTED_FORMAT);
}

std::optional<TextEncoding> byteOrderEncoding(Data bytes) {
  if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) {
    return TextEncoding::UTF8;
  }

  if (bytes.size() >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe) {
    return TextEncoding::UTF16_LE;
  }

  if (bytes.size() >= 2 && bytes[0] == 0xfe && bytes[1] == 0xff) {
    return TextEncoding::UTF16_BE;
  }

  return {};
}

std::optional<TextEncoding> languageEncoding(std::uint32_t language) {
  const auto primary = language & 0x3ff;

  if (primary == 0x19 || primary == 0x22 || primary == 0x23 || primary == 0x02 || primary == 0x2f || primary == 0x3f ||
      primary == 0x40) {
    return TextEncoding::WINDOWS_1251;
  }

  constexpr std::array<std::uint32_t, 18> WESTERN_LANGUAGES = {0x09, 0x0c, 0x07, 0x10, 0x0a, 0x16, 0x13, 0x06, 0x1d,
                                                               0x14, 0x0b, 0x0f, 0x03, 0x21, 0x36, 0x41, 0x2d, 0x3e};

  if (std::ranges::find(WESTERN_LANGUAGES, primary) != WESTERN_LANGUAGES.end()) {
    return TextEncoding::WINDOWS_1252;
  }

  return {};
}

struct Uri {
  const chm::Entry *entry{};
  std::string fragment;
};

struct TocItem {
  std::string title;
  std::string target;
  std::string fallback;
  const chm::Entry *page{};
  std::size_t parent{NO_PARENT};
  unsigned depth{};
};

class ChmBook {
public:
  ChmBook(const std::filesystem::path &source, const Bytes &input, const Limits &limits)
      : limits(limits), budget{limits},
        archive(input, {limits.maxFileBytes, limits.maxExpandedBytes, limits.maxChmEntries, limits.maxChmIndexBytes,
                        limits.maxChmWorkUnits}),
        writer(document, limits, limits.maxTextParagraphBytes, &budget.remaining, &budget.retainedRemaining),
        language(archive.languageId()) {
    document.source = source;

    const auto title = source.stem().u8string();
    const auto filename = source.filename().u8string();

    budget.retain(title.size());
    document.title.assign(reinterpret_cast<const char *>(title.data()), title.size());
    sourceName = asciiLower(std::string_view(reinterpret_cast<const char *>(filename.data()), filename.size()));

    for (const auto &entry : archive.entries()) {
      budget.spend(entry.name.size() + 1);
      budget.reserve(entry.name.size() + sizeof(const chm::Entry *));
      entries.emplace(asciiLower(entry.name), &entry);
    }
  }

  Document read() {
    systemMetadata();
    contentsMetadata();
    buildSpine();

    if (spine.empty()) {
      failChm("archive contains no supported HTML topics", ErrorCode::UNSUPPORTED_FORMAT);
    }

    for (const auto *entry : spine) {
      appendPage(*entry);
    }

    writer.flush();
    resolveBookLinks(document);
    authorContents();
    retainResolvedContents(document);

    return std::move(document);
  }

private:
  const chm::Entry *find(std::string_view name) {
    budget.spend(name.size() + 1);

    const auto found = entries.find(asciiLower(name));

    return found == entries.end() ? nullptr : found->second;
  }

  static int hex(unsigned char value) {
    if (value >= '0' && value <= '9') {
      return value - '0';
    }

    if (value >= 'a' && value <= 'f') {
      return value - 'a' + 10;
    }

    if (value >= 'A' && value <= 'F') {
      return value - 'A' + 10;
    }

    return -1;
  }

  std::optional<std::string> percentDecoded(std::string_view value) {
    std::string result;

    budget.spend(value.size());

    for (std::size_t index = 0; index < value.size(); ++index) {
      unsigned char byte = static_cast<unsigned char>(value[index]);

      if (byte == '%') {
        if (value.size() - index < 3 || hex(value[index + 1]) < 0 || hex(value[index + 2]) < 0) {
          return {};
        }

        byte = static_cast<unsigned char>(hex(value[index + 1]) * 16 + hex(value[index + 2]));
        index += 2;
      }

      if (byte < 32 || byte == 127) {
        return {};
      }

      result += static_cast<char>(byte == '\\' ? '/' : byte);
    }

    return result;
  }

  Uri resolveUri(std::string_view base, std::string_view raw) {
    raw = trimmed(raw);
    budget.spend(raw.size() + base.size() + 1);

    if (raw.empty() || raw.starts_with("//") || raw.starts_with("\\\\")) {
      return {};
    }

    const auto lower = asciiLower(raw);
    const bool helpProtocol = lower.starts_with("ms-its:") || lower.starts_with("mk:@msitstore:");
    const auto separator = raw.find("::");

    if (helpProtocol || separator != std::string_view::npos) {
      if (separator == std::string_view::npos) {
        return {};
      }

      const auto prefixLength = lower.starts_with("ms-its:") ? 7U : lower.starts_with("mk:@msitstore:") ? 14U : 0U;

      if (separator < prefixLength) {
        return {};
      }

      const auto prefix = percentDecoded(raw.substr(prefixLength, separator - prefixLength));

      if (!prefix || prefix->find("://") != std::string::npos || prefix->starts_with("//")) {
        return {};
      }

      if (!prefix->empty()) {
        const auto slash = prefix->find_last_of('/');
        const auto basename = std::string_view(*prefix).substr(slash == std::string::npos ? 0 : slash + 1);

        if (asciiLower(basename) != sourceName) {
          return {};
        }
      }

      raw.remove_prefix(separator + 2);
    } else if (raw.find(':') != std::string_view::npos) {
      return {};
    }

    const auto hash = raw.find('#');
    auto path = raw.substr(0, hash);
    const auto fragment = hash == std::string_view::npos ? std::string_view{} : raw.substr(hash + 1);

    path = path.substr(0, path.find('?'));

    if (std::ranges::any_of(fragment, [](unsigned char byte) {
          return byte < 32 || byte == 127;
        })) {
      return {};
    }

    const auto decoded = percentDecoded(path);

    if (!decoded || decoded->find(':') != std::string::npos || decoded->starts_with("//")) {
      return {};
    }

    std::string combined;

    if (decoded->empty()) {
      combined = base;
    } else if (decoded->front() == '/') {
      combined = *decoded;
    } else {
      const auto slash = base.find_last_of('/');

      combined.assign(base.substr(0, slash == std::string_view::npos ? 0 : slash + 1));
      combined += *decoded;
    }

    std::vector<std::string_view> parts;
    std::string_view remaining(combined);

    while (!remaining.empty()) {
      const auto slash = remaining.find('/');
      const auto part = remaining.substr(0, slash);

      if (part == "..") {
        if (parts.empty()) {
          return {};
        }

        parts.pop_back();
      } else if (!part.empty() && part != ".") {
        parts.push_back(part);
      }

      if (slash == std::string_view::npos) {
        break;
      }

      remaining.remove_prefix(slash + 1);
    }

    std::string normalized;

    for (const auto part : parts) {
      normalized += '/';
      normalized += part;
    }

    const auto *entry = normalized.empty() ? nullptr : find(normalized);

    return {entry, std::string(fragment)};
  }

  std::string target(const Uri &uri) {
    if (!uri.entry) {
      return {};
    }

    std::string encoded;
    auto path = std::string_view(uri.entry->name);

    if (path.starts_with('/')) {
      path.remove_prefix(1);
    }

    budget.spend(path.size() + uri.fragment.size());

    for (const auto byte : path) {
      if (byte == '%') {
        encoded += "%25";
      } else if (byte == '#') {
        encoded += "%23";
      } else if (byte == '?') {
        encoded += "%3F";
      } else {
        encoded += byte;
      }
    }

    if (!uri.fragment.empty()) {
      encoded += '#';
      encoded += uri.fragment;
    }

    return internalTarget({}, encoded);
  }

  std::optional<TextEncoding> declaredEncoding(Data bytes) {
    budget.spend(bytes.size());

    const auto parsed = parseHtml(bytes);
    const MarkupNode root(lxb_dom_interface_node(lxb_dom_document_element(&parsed->dom_document)));
    std::optional<TextEncoding> encoding;
    const auto inspect = [&](MarkupNode node) {
      budget.spend();

      if (encoding || node.name() != "meta") {
        return;
      }

      auto charset = node.attribute("charset");

      if (charset.empty() && asciiLower(node.attribute("http-equiv")) == "content-type") {
        const auto content = node.attribute("content");
        const auto lower = asciiLower(content);
        const auto marker = lower.find("charset");

        if (marker != std::string_view::npos) {
          auto tail = trimmed(content.substr(marker + 7));

          if (tail.starts_with('=')) {
            tail = trimmed(tail.substr(1));

            if (!tail.empty() && (tail.front() == '\'' || tail.front() == '"')) {
              const auto quote = tail.front();

              tail.remove_prefix(1);
              charset = tail.substr(0, tail.find(quote));
            } else {
              charset = tail.substr(0, tail.find_first_of("; \t\r\n"));
            }
          }
        }
      }

      if (!charset.empty()) {
        encoding = namedEncoding(charset);
      }
    };

    auto visitor = inspect;

    walk(root, visitor);

    return encoding;
  }

  std::string decode(Data bytes, bool html) {
    budget.spend(bytes.size());

    auto encoding = byteOrderEncoding(bytes);

    if (!encoding && html) {
      encoding = declaredEncoding(bytes);
    }

    if (!encoding && !html) {
      const auto raw = std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size());
      const auto trimmedRaw = trimmed(raw);

      if (trimmedRaw.starts_with("@charset")) {
        const auto first = trimmedRaw.find('"');
        const auto last = first == std::string_view::npos ? first : trimmedRaw.find('"', first + 1);

        if (last != std::string_view::npos) {
          encoding = namedEncoding(trimmedRaw.substr(first + 1, last - first - 1));
        }
      }
    }

    if (!encoding) {
      encoding = languageEncoding(language);
    }

    if (!encoding && std::ranges::all_of(bytes, [](std::uint8_t byte) {
          return byte < 128;
        })) {
      encoding = TextEncoding::UTF8;
    }

    if (!encoding) {
      failChm("no supported encoding evidence for this topic", ErrorCode::UNSUPPORTED_FORMAT);
    }

    Limits decoding = limits;

    decoding.maxExpandedBytes = limits.maxExpandedBytes - budget.expanded;

    // decodeText admits each UTF-8 growth against the remaining aggregate allowance before allocating it.
    auto text = decodeText(bytes, *encoding, decoding);

    budget.reserve(text.size());

    return text;
  }

  std::string optionalString(Data bytes) {
    const auto end = std::ranges::find(bytes, std::uint8_t{0});

    bytes = bytes.first(static_cast<std::size_t>(end - bytes.begin()));

    try {
      return decode(bytes, false);
    } catch (const ReaderError &error) {
      if (error.code == ErrorCode::LIMIT_EXCEEDED) {
        throw;
      }

      return {};
    }
  }

  void systemMetadata() {
    // HTML Help #SYSTEM consists of a version DWORD followed by type/size WORD records.
    const auto *entry = find("/#SYSTEM");

    if (!entry) {
      return;
    }

    const auto bytes = archive.read(entry->name);
    std::map<std::uint16_t, Data> records;
    std::size_t pos = 4;

    budget.spend(bytes.size());

    while (pos <= bytes.size() && bytes.size() - pos >= 4) {
      const auto type = shortAt(bytes, pos);
      const auto length = shortAt(bytes, pos + 2);

      pos += 4;

      if (length > bytes.size() - pos) {
        break;
      }

      records.try_emplace(type, bytes.subspan(pos, length));
      pos += length;
    }

    if (const auto found = records.find(4); found != records.end() && found->second.size() >= 4) {
      language = longAt(found->second, 0);
    }

    if (const auto found = records.find(0); found != records.end()) {
      contentsName = optionalString(found->second);
    }

    if (const auto found = records.find(2); found != records.end()) {
      defaultTopic = optionalString(found->second);
    }

    if (const auto found = records.find(3); found != records.end()) {
      auto title = optionalString(found->second);

      if (!title.empty()) {
        budget.retain(title.size());
        document.title = std::move(title);
      }
    }
  }

  void parseContents(MarkupNode node, unsigned listDepth = 0, std::size_t parent = NO_PARENT, unsigned depth = 0) {
    requireSize(depth, MAX_TOC_DEPTH, "CHM contents nesting");
    budget.spend();

    if (node.name() == "ul" || node.name() == "ol") {
      ++listDepth;
    }

    if (node.name() == "li") {
      std::string_view title;
      std::string_view local;

      for (auto child = node.firstChild(); child; child = child.nextSibling()) {
        budget.spend();

        if (child.name() != "object" || asciiLower(child.attribute("type")) != "text/sitemap") {
          continue;
        }

        for (auto parameter = child.firstChild(); parameter; parameter = parameter.nextSibling()) {
          budget.spend();

          if (parameter.name() != "param") {
            continue;
          }

          const auto key = asciiLower(parameter.attribute("name"));

          if (key == "name") {
            title = parameter.attribute("value");
          } else if (key == "local") {
            local = parameter.attribute("value");
          }
        }
      }

      if (!title.empty()) {
        requireSize(toc.size() + 1, limits.maxBlocks, "CHM contents entries");
        requireSize(title.size(), limits.maxTextParagraphBytes, "CHM contents title");

        const auto uri = resolveUri(contentsPath, local);
        TocItem item;

        budget.reserve(title.size() + sizeof(TocItem));
        item.title = title;
        item.page = uri.entry && htmlPage(uri.entry->name) ? uri.entry : nullptr;
        item.target = item.page ? target(uri) : std::string{};
        item.parent = parent;
        item.depth = listDepth == 0 ? 0 : listDepth - 1;
        budget.reserve(item.target.size());
        parent = toc.size();
        toc.push_back(std::move(item));
      }
    }

    for (auto child = node.firstChild(); child; child = child.nextSibling()) {
      parseContents(child, listDepth, parent, depth + 1);
    }
  }

  void contentsMetadata() {
    const chm::Entry *contents{};

    if (!contentsName.empty()) {
      contents = resolveUri({}, contentsName).entry;
    }

    if (!contents) {
      for (const auto &entry : archive.entries()) {
        budget.spend();

        if (asciiLower(entry.name).ends_with(".hhc")) {
          contents = &entry;

          break;
        }
      }
    }

    if (!contents) {
      return;
    }

    contentsPath = contents->name.substr(1);
    std::string decoded;

    const auto encoded = archive.read(contents->name);

    try {
      decoded = decode(encoded, true);
    } catch (const ReaderError &error) {
      if (error.code == ErrorCode::LIMIT_EXCEEDED) {
        throw;
      }

      return;
    }

    budget.spend(decoded.size());

    const auto dom = parseHtml(Data(reinterpret_cast<const std::uint8_t *>(decoded.data()), decoded.size()));
    const MarkupNode root(lxb_dom_interface_node(lxb_dom_document_element(&dom->dom_document)));

    parseContents(root);

    for (std::size_t index = toc.size(); index != 0; --index) {
      auto &item = toc[index - 1];

      if (item.target.empty()) {
        item.target = std::move(item.fallback);
      }

      if (item.parent != NO_PARENT && !item.target.empty()) {
        budget.spend(item.target.size());
        budget.reserve(item.target.size());
        toc[item.parent].fallback = item.target;
      }
    }
  }

  void buildSpine() {
    std::set<std::string_view> visited;
    const auto include = [&](const chm::Entry *entry) {
      if (entry && htmlPage(entry->name) && visited.insert(entry->name).second) {
        budget.reserve(sizeof(const chm::Entry *));
        spine.push_back(entry);
      }
    };

    if (!defaultTopic.empty()) {
      include(resolveUri({}, defaultTopic).entry);
    }

    for (const auto &item : toc) {
      include(item.page);
    }

    for (const auto &entry : archive.entries()) {
      budget.spend();
      include(&entry);
    }
  }

  std::string image(std::string_view base, std::string_view name) {
    const auto uri = resolveUri(base, name);

    if (!uri.entry) {
      return {};
    }

    const auto &entry = *uri.entry;

    if (document.resources.contains(entry.name)) {
      return entry.name;
    }

    const auto encoded = archive.read(entry.name);
    std::string_view media;

    if (encoded.size() >= 8 && encoded[0] == 0x89 && encoded[1] == 'P' && encoded[2] == 'N' && encoded[3] == 'G' &&
        encoded[4] == 13 && encoded[5] == 10 && encoded[6] == 26 && encoded[7] == 10) {
      media = "image/png";
    } else if (encoded.size() >= 3 && encoded[0] == 0xff && encoded[1] == 0xd8 && encoded[2] == 0xff) {
      media = "image/jpeg";
    } else if (encoded.size() >= 6 && encoded[0] == 'G' && encoded[1] == 'I' && encoded[2] == 'F' &&
               encoded[3] == '8' && (encoded[4] == '7' || encoded[4] == '9') && encoded[5] == 'a') {
      media = "image/gif";
    } else if (encoded.size() >= 2 && encoded[0] == 'B' && encoded[1] == 'M') {
      media = "image/bmp";
    } else {
      return {};
    }

    requireSize(encoded.size(), limits.maxImageBytes, "CHM encoded image");
    budget.spend(encoded.size());
    budget.reserve(encoded.size() + entry.name.size());
    budget.retain(encoded.size() + entry.name.size() + media.size());

    Resource resource;

    resource.mediaType = media;
    resource.bytes.assign(encoded.begin(), encoded.end());
    document.resources.emplace(entry.name, std::move(resource));

    return entry.name;
  }

  std::string stylesheet(std::string_view base, std::string_view name) {
    const auto uri = resolveUri(base, name);

    if (!uri.entry || limits.maxStyleBytes == 0) {
      return {};
    }

    const auto &entry = *uri.entry;
    const auto cached = stylesheets.find(entry.name);

    if (ignoredStylesheets.contains(entry.name)) {
      return {};
    }

    if (cached != stylesheets.end()) {
      budget.spend(cached->second.size());

      return cached->second;
    }

    if (entry.length > limits.maxStyleBytes - styleBytes || stylesheets.size() >= limits.maxStyleSheets) {
      return {};
    }

    std::string decoded;
    const auto encoded = archive.read(entry.name);

    try {
      decoded = decode(encoded, false);
    } catch (const ReaderError &error) {
      if (error.code == ErrorCode::LIMIT_EXCEEDED) {
        throw;
      }

      ignoredStylesheets.insert(entry.name);

      return {};
    }

    if (decoded.size() > limits.maxStyleBytes - styleBytes) {
      ignoredStylesheets.insert(entry.name);

      return {};
    }

    styleBytes += decoded.size();
    budget.spend(decoded.size());

    const auto [stored, inserted] = stylesheets.emplace(entry.name, std::move(decoded));

    return stored->second;
  }

  void appendPage(const chm::Entry &entry) {
    const auto decoded = decode(archive.read(entry.name), true);
    const auto base = std::string_view(entry.name).substr(1);
    auto options = markupOptions(document, limits);

    options.link = [&](std::string_view href) {
      return target(resolveUri(base, href));
    };
    options.stylesheet = [&](std::string_view href) {
      return stylesheet(base, href);
    };
    options.styles.sharedWorkRemaining = &budget.remaining;
    options.sharedWorkRemaining = &budget.remaining;

    const auto resolveImage = [&](std::string_view uri) {
      return image(base, uri);
    };

    budget.spend(decoded.size());
    writer.anchor(target({&entry, {}}));
    appendHtml(Data(reinterpret_cast<const std::uint8_t *>(decoded.data()), decoded.size()), writer, resolveImage, base,
               options);
  }

  void authorContents() {
    if (toc.empty()) {
      return;
    }

    auto headings = std::move(document.contents);

    document.contents.clear();

    for (const auto &item : toc) {
      if (item.target.empty()) {
        continue;
      }

      requireSize(document.contents.size() + 1, limits.maxBlocks, "CHM retained contents");
      budget.spend(item.target.size() + item.title.size());
      budget.reserve(item.target.size() + item.title.size());
      budget.retain(item.target.size() + item.title.size());
      document.contents.push_back({item.title, item.target, item.depth});
    }

    retainResolvedContents(document);

    if (document.contents.empty()) {
      document.contents = std::move(headings);
    }
  }

  const Limits &limits;
  BookBudget budget;
  chm::ChmArchive archive;
  Document document;
  BlockWriter writer;
  std::string sourceName;
  std::uint32_t language{};
  std::string contentsName;
  std::string contentsPath;
  std::string defaultTopic;
  std::map<std::string, const chm::Entry *> entries;
  std::vector<TocItem> toc;
  std::vector<const chm::Entry *> spine;
  std::unordered_map<std::string, std::string> stylesheets;
  std::set<std::string> ignoredStylesheets;
  std::size_t styleBytes{};
};
} // namespace

Document loadChm(const std::filesystem::path &source, const Bytes &bytes, const Limits &limits) {
  ChmBook book(source, bytes, limits);

  return book.read();
}
} // namespace reader::formats
