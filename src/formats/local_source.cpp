// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "local_source.hpp"
#include "internal.hpp"

#include <algorithm>
#include <fstream>
#include <unordered_map>

namespace reader::formats {
namespace {
bool external(std::string_view uri) {
  return uri.starts_with("//") || uri.find(':') != std::string_view::npos;
}

std::string pathKey(const std::filesystem::path &path) {
  const auto utf8 = path.generic_u8string();

  return {reinterpret_cast<const char *>(utf8.data()), utf8.size()};
}

bool inside(const std::filesystem::path &root, const std::filesystem::path &path) {
  auto entry = path.begin();

  for (const auto &part : root) {
    if (entry == path.end() || *entry != part)
      return false;

    ++entry;
  }

  return entry != path.end();
}

void alternative(Block &block, const ImageBlock &image) {
  Paragraph paragraph;
  Span span;

  span.text = image.alternative;
  paragraph.spans.push_back(std::move(span));
  block = std::move(paragraph);
}
} // namespace

std::size_t documentTextBytes(const Document &document, std::size_t maximum) {
  std::size_t used{};
  auto charge = [&](std::string_view text) {
    if (text.size() > maximum - used)
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Document text exceeds the expanded-content limit");

    used += text.size();
  };

  charge(document.title);
  charge(document.author);

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      charge(paragraph->codeLanguage);

      for (const auto &span : paragraph->spans) {
        charge(span.text);
        charge(span.link);
      }
    } else {
      const auto &image = std::get<ImageBlock>(block);

      charge(image.resource);
      charge(image.alternative);
    }
  }

  for (const auto &entry : document.contents) {
    charge(entry.title);
    charge(entry.target);
  }

  for (const auto &[key, index] : document.anchors) {
    (void)index;
    charge(key);
  }

  return used;
}

LocalSource::LocalSource(const std::filesystem::path &source, const Limits &limits) : limits(limits) {
  std::error_code error;
  const auto canonical = std::filesystem::canonical(source, error);

  if (error || !std::filesystem::is_regular_file(canonical, error) || error)
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot resolve the local source document");

  root = canonical.parent_path();
}

void LocalSource::reserveContent(std::size_t bytes) {
  if (bytes <= contentBytes)
    return;

  if (bytes > limits.maxExpandedBytes || assetBytes > limits.maxExpandedBytes - bytes)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Local document exceeds the expanded-content limit");

  contentBytes = bytes;
}

void LocalSource::chargeAsset(std::size_t bytes) {
  if (bytes > limits.maxExpandedBytes - contentBytes - assetBytes)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Local resources exceed the expanded-content limit");

  assetBytes += bytes;
}

std::filesystem::path LocalSource::resolve(std::string_view uri) const {
  const auto relative = resolvePath({}, uri);
  const std::u8string utf8(relative.begin(), relative.end());
  std::error_code error;
  const auto path = std::filesystem::canonical(root / std::filesystem::path(utf8), error);

  if (error)
    throw ReaderError(ErrorCode::IO_ERROR, "A local document resource is missing or unreadable");

  if (!inside(root, path))
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "A local resource escapes the document directory");

  if (!std::filesystem::is_regular_file(path, error) || error)
    throw ReaderError(ErrorCode::IO_ERROR, "A local document resource is not a regular file");

  return path;
}

std::vector<std::uint8_t> LocalSource::read(const std::filesystem::path &path, std::size_t maximum) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);

  if (!input)
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot open a local document resource");

  const auto end = input.tellg();

  if (end < 0 || static_cast<std::uintmax_t>(end) > maximum)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Local resource exceeds its configured byte limit");

  const auto size = static_cast<std::size_t>(end);

  chargeAsset(size);

  std::vector<std::uint8_t> bytes(size);

  input.seekg(0);

  if (size && !input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(size)))
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot read the complete local resource");

  if (input.peek() != std::char_traits<char>::eof())
    throw ReaderError(ErrorCode::IO_ERROR, "Local resource changed while reading");

  return bytes;
}

std::string LocalSource::stylesheet(std::string_view uri) {
  if (uri.empty() || external(uri) || !limits.maxStyleBytes || !limits.maxStyleSheets)
    return {};

  const auto path = resolve(uri);
  const auto key = pathKey(path);

  if (const auto found = styles.find(key); found != styles.end())
    return found->second;

  if (styles.size() >= limits.maxStyleSheets)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Too many local stylesheets");

  auto bytes = read(path, std::min(limits.maxStyleBytes - styleBytes, limits.maxFileBytes));

  styleBytes += bytes.size();

  std::string text(bytes.begin(), bytes.end());

  styles.emplace(key, text);

  return text;
}

void LocalSource::resolveImages(Document &document) {
  struct PendingImage {
    std::filesystem::path path;
    std::string resource;
    std::string media;
  };

  std::vector<PendingImage> pending;
  std::unordered_map<std::string, std::string> loaded;

  for (auto &block : document.blocks) {
    auto *image = std::get_if<ImageBlock>(&block);

    if (!image)
      continue;

    if (image->resource.empty() || external(image->resource)) {
      alternative(block, *image);

      continue;
    }

    const auto path = resolve(image->resource);
    const auto key = pathKey(path);
    const auto media = inferMediaType(key);

    if (media == "image/svg+xml" || media == "application/octet-stream") {
      alternative(block, *image);

      continue;
    }

    if (const auto found = loaded.find(key); found != loaded.end()) {
      image->resource = found->second;

      continue;
    }

    const auto resource = "reader:local-image:" + std::to_string(loaded.size());

    pending.push_back({path, resource, media});
    loaded.emplace(key, resource);
    image->resource = resource;
  }

  // Admit the complete final text/identifier model before reading any payload.
  reserveContent(documentTextBytes(document, limits.maxExpandedBytes));

  for (const auto &image : pending) {
    auto bytes = read(image.path, std::min(limits.maxImageBytes, limits.maxFileBytes));

    document.resources.emplace(image.resource, Resource{std::move(bytes), image.media});
  }
}
} // namespace reader::formats
