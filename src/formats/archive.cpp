// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"
#include "zip_archive.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <miniz.h>
#include <set>

namespace reader::formats {
namespace {
constexpr unsigned MAX_NAVIGATION_NESTING = 256;

bool hasToken(std::string_view value, std::string_view token) {
  std::size_t start{};

  while (start < value.size()) {
    const auto end = value.find_first_of(" \t\r\n", start);

    if (value.substr(start, end == std::string_view::npos ? end : end - start) == token)
      return true;
    if (end == std::string_view::npos)
      break;
    start = end + 1;
  }

  return false;
}

void appendNavList(pugi::xml_node list, Document &document, std::string_view base, const Limits &limits,
                   unsigned depth = 0) {
  requireSize(depth, MAX_NAVIGATION_NESTING, "EPUB navigation nesting");

  for (auto item : list.children()) {
    if (localName(item.name()) != "li")
      continue;

    const auto link = child(item, "a");
    const auto target = internalTarget(base, link.attribute("href").value());
    const auto title = nodeText(link);

    if (!target.empty() && !title.empty()) {
      if (document.contents.size() >= limits.maxBlocks)
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "EPUB contents exceed the configured limit");
      document.contents.push_back({title, target, depth});
    }

    for (auto nested : item.children()) {
      if (localName(nested.name()) == "ol")
        appendNavList(nested, document, base, limits, depth + 1);
    }
  }
}

void appendNavigation(pugi::xml_node node, Document &document, std::string_view base, const Limits &limits,
                      unsigned depth = 0) {
  requireSize(depth, MAX_NAVIGATION_NESTING, "EPUB navigation nesting");

  if (localName(node.name()) == "nav") {
    bool isContents{};

    for (auto attribute : node.attributes()) {
      if (localName(attribute.name()) == "type" && hasToken(attribute.value(), "toc"))
        isContents = true;
    }

    if (isContents || std::string_view(node.attribute("role").value()) == "doc-toc") {
      appendNavList(child(node, "ol"), document, base, limits);

      return;
    }
  }

  for (auto candidate : node.children())
    appendNavigation(candidate, document, base, limits, depth + 1);
}

Document loadEpub(ZipArchive &archive, const Limits &limits) {
  if (archive.contains("META-INF/encryption.xml")) {
    const auto encryption = archive.read("META-INF/encryption.xml", limits.maxExpandedBytes);

    pugi::xml_document xml;

    parseXml(xml, encryption);

    if (descendant(xml, "EncryptedData"))
      throw ReaderError(ErrorCode::UNSUPPORTED_DRM, "EPUB encrypted resources are unsupported");
  }

  const auto container = archive.read("META-INF/container.xml", limits.maxExpandedBytes);

  pugi::xml_document containerXml;

  parseXml(containerXml, container);

  const auto rootfile = descendant(containerXml, "rootfile");
  const auto packageName = resolvePath({}, rootfile.attribute("full-path").value());
  const auto package = archive.read(packageName, limits.maxExpandedBytes);

  pugi::xml_document packageXml;

  parseXml(packageXml, package);

  const auto root = packageXml.document_element();

  if (localName(root.name()) != "package")
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "EPUB package root is missing");

  Document document;

  const auto metadata = child(root, "metadata");

  document.title = nodeText(child(metadata, "title"));
  document.author = nodeText(child(metadata, "creator"));
  document.language = declaredNaturalLanguage(child(metadata, "language").child_value());

  struct Item {
    std::string path;
    std::string media;
    std::string properties;
  };

  std::unordered_map<std::string, Item> manifest;

  for (auto item : child(root, "manifest").children()) {
    if (localName(item.name()) != "item")
      continue;

    std::string id = item.attribute("id").value();
    Item value{resolvePath(packageName, item.attribute("href").value()), item.attribute("media-type").value(),
               item.attribute("properties").value()};

    if (id.empty() || !manifest.emplace(std::move(id), std::move(value)).second)
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "EPUB manifest id is empty or duplicated");
  }

  BlockWriter writer(document, limits);
  std::size_t expandedBytes{};
  std::set<std::string> loaded;
  std::map<std::string, std::string> stylesheets;
  std::size_t styleBytes{};
  const auto appendDocument = [&](const Item &item) {
    if (item.media != "application/xhtml+xml" && item.media != "text/html")
      throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "EPUB reading item is not HTML");

    auto content = archive.read(item.path, limits.maxExpandedBytes - expandedBytes);

    expandedBytes += content.size();

    const auto image = [&](std::string_view uri) {
      const auto path = resolvePath(item.path, uri);

      if (!document.resources.contains(path)) {
        auto bytes = archive.read(path, std::min(limits.maxImageBytes, limits.maxExpandedBytes - expandedBytes));

        expandedBytes += bytes.size();

        auto media = inferMediaType(path);

        for (const auto &[id, candidate] : manifest) {
          if (candidate.path == path)
            media = candidate.media;
        }

        document.resources.emplace(path, Resource{std::move(bytes), std::move(media)});
      }

      return path;
    };

    auto options = markupOptions(document, limits);

    options.stylesheet = [&](std::string_view uri) -> std::string {
      const auto uriPath = uri.substr(0, uri.find_first_of("?#"));

      if (uriPath.empty() || uriPath.starts_with("//") || uriPath.find(':') != std::string_view::npos) {
        return {};
      }

      const auto path = resolvePath(item.path, uri);
      const auto cached = stylesheets.find(path);

      if (cached != stylesheets.end()) {
        return cached->second;
      }

      const bool declared = std::ranges::any_of(manifest, [&](const auto &entry) {
        return entry.second.path == path && entry.second.media == "text/css";
      });

      if (!declared || !archive.contains(path) || stylesheets.size() == limits.maxStyleSheets) {
        return {};
      }

      Bytes bytes;

      try {
        bytes =
          archive.read(path, std::min(limits.maxStyleBytes - styleBytes, limits.maxExpandedBytes - expandedBytes));
      } catch (const ReaderError &error) {
        if (error.code != ErrorCode::LIMIT_EXCEEDED) {
          throw;
        }

        // Optional CSS cannot exhaust the book's remaining content allowance.
        return {};
      }

      expandedBytes += bytes.size();
      styleBytes += bytes.size();

      std::string text(bytes.begin(), bytes.end());

      stylesheets.emplace(path, text);

      return text;
    };

    if (item.media == "application/xhtml+xml") {
      auto contentLimits = limits;

      contentLimits.maxExpandedBytes = limits.maxExpandedBytes - expandedBytes + content.size();

      const auto chargeDecoded = [&](std::size_t decodedBytes) {
        if (decodedBytes > content.size()) {
          const auto extra = decodedBytes - content.size();

          requireSize(extra, limits.maxExpandedBytes - expandedBytes, "EPUB decoded XHTML content");
          expandedBytes += extra;
        }
      };

      appendXhtml(content, writer, image, item.path, contentLimits, chargeDecoded, options);
    } else {
      appendHtml(content, writer, image, item.path, options);
    }
    loaded.insert(item.path);
  };

  for (auto reference : child(root, "spine").children()) {
    if (localName(reference.name()) != "itemref" || std::string_view(reference.attribute("linear").value()) == "no")
      continue;

    const auto item = manifest.find(reference.attribute("idref").value());

    if (item == manifest.end())
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "EPUB spine references a missing manifest item");
    if (!loaded.contains(item->second.path))
      appendDocument(item->second);
  }

  // Follow book-local HTML note links only after the main spine. Copy the pending
  // paths before appending blocks, because growing the block vector invalidates references.
  for (std::size_t block = 0; block < document.blocks.size(); ++block) {
    std::vector<std::string> linkedPaths;

    if (const auto *paragraph = std::get_if<Paragraph>(&document.blocks[block])) {
      for (const auto &span : paragraph->spans) {
        if (!span.link.empty())
          linkedPaths.push_back(targetDocumentPath(span.link));
      }
    }

    for (const auto &path : linkedPaths) {
      if (loaded.contains(path))
        continue;

      for (const auto &[id, candidate] : manifest) {
        if (candidate.path == path && (candidate.media == "application/xhtml+xml" || candidate.media == "text/html")) {
          appendDocument(candidate);

          break;
        }
      }
    }
  }

  std::string navigationPath;
  std::string ncxPath;

  for (const auto &[id, item] : manifest) {
    if (hasToken(item.properties, "nav"))
      navigationPath = item.path;
    if (item.media == "application/x-dtbncx+xml")
      ncxPath = item.path;
  }

  const auto toc = manifest.find(child(root, "spine").attribute("toc").value());

  if (toc != manifest.end())
    ncxPath = toc->second.path;

  if (!navigationPath.empty() || !ncxPath.empty()) {
    const auto path = navigationPath.empty() ? ncxPath : navigationPath;
    const auto bytes = archive.read(path, limits.maxExpandedBytes - expandedBytes);

    pugi::xml_document navigation;

    parseXml(navigation, bytes);

    auto fallback = std::move(document.contents);

    document.contents.clear();

    if (navigationPath.empty())
      appendNcx(descendant(navigation, "navMap"), document, path, limits);
    else
      appendNavigation(navigation, document, path, limits);

    retainResolvedContents(document);

    if (document.contents.empty())
      document.contents = std::move(fallback);
  }

  if (document.blocks.empty())
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "EPUB spine has no readable content");

  retainResolvedContents(document);

  return document;
}
} // namespace

Document loadArchive(Bytes bytes, BookFormat format, const Limits &limits) {
  ZipArchive archive(std::move(bytes), limits);

  if (format == BookFormat::EPUB)
    return loadEpub(archive, limits);

  auto names = archive.names();

  std::erase_if(names, [](std::string name) {
    std::ranges::transform(name, name.begin(), [](unsigned char ch) {
      return static_cast<char>(std::tolower(ch));
    });

    return !name.ends_with(".fb2");
  });

  if (names.size() != 1)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "FB2.ZIP must contain exactly one FB2 document");

  return loadFb2(archive.read(names.front(), limits.maxExpandedBytes), limits);
}
} // namespace reader::formats
