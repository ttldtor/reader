// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"

#include <algorithm>
#include <mobi/book.hpp>

namespace reader::formats {
namespace {
[[noreturn]] void rethrowCoreError(const mobi::Error &error) {
  switch (error.code()) {
  case mobi::ErrorCode::UNSUPPORTED_ENCRYPTION:
    throw ReaderError(ErrorCode::UNSUPPORTED_DRM, error.what());
  case mobi::ErrorCode::UNSUPPORTED_FORMAT:
    throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, error.what());
  case mobi::ErrorCode::LIMIT_EXCEEDED:
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, error.what());
  case mobi::ErrorCode::INVALID_DATA:
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, error.what());
  }

  throw ReaderError(ErrorCode::INVALID_DOCUMENT, error.what());
}

mobi::Limits coreLimits(const Limits &limits) {
  mobi::Limits result;

  result.maxInputBytes = limits.maxFileBytes;
  result.maxExpandedBytes = limits.maxExpandedBytes;
  result.maxResourceBytes = limits.maxExpandedBytes;
  result.maxMetadataBytes = std::min(result.maxMetadataBytes, limits.maxExpandedBytes);

  return result;
}
} // namespace

Document loadMobi(std::span<const std::uint8_t> bytes, const Limits &limits) {
  mobi::Book book;

  try {
    book = mobi::parse(bytes, coreLimits(limits));
  } catch (const mobi::Error &error) {
    rethrowCoreError(error);
  }

  Document document;

  document.title = std::move(book.metadata.title);

  for (const auto &author : book.metadata.authors) {
    if (!document.author.empty()) {
      document.author += ", ";
    }

    document.author += author;
  }

  std::size_t retained{};

  for (auto &resource : book.resources) {
    if (!resource.mediaType.starts_with("image/")) {
      continue;
    }

    requireSize(resource.bytes.size(), limits.maxImageBytes, "MOBI encoded image");
    requireSize(resource.bytes.size(), limits.maxExpandedBytes - retained, "MOBI retained images");

    retained += resource.bytes.size();

    const auto id = resolvePath({}, resource.id);
    const auto inserted =
      document.resources.emplace(id, Resource{std::move(resource.bytes), std::move(resource.mediaType)});

    if (!inserted.second) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Duplicate MOBI resource path");
    }
  }

  BlockWriter writer(document, limits);

  for (const auto &section : book.sections) {
    requireSize(section.html.size(), limits.maxExpandedBytes - retained, "MOBI reconstructed HTML");

    retained += section.html.size();

    const auto image = [&](std::string_view uri) {
      const auto id = resolvePath(section.id, uri);

      if (!document.resources.contains(id)) {
        throw ReaderError(ErrorCode::INVALID_IMAGE, "MOBI image references a missing local resource: " + id);
      }

      return id;
    };

    const auto markup = std::span(reinterpret_cast<const std::uint8_t *>(section.html.data()), section.html.size());

    appendHtml(markup, writer, image, section.id, markupOptions(document, limits));
  }

  auto headingContents = std::move(document.contents);

  document.contents.clear();

  for (const auto &entry : book.navigation) {
    if (document.contents.size() >= limits.maxBlocks) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "MOBI contents exceed the configured limit");
    }

    const auto target = internalTarget({}, entry.target);

    if (!target.empty() && !entry.label.empty()) {
      document.contents.push_back({entry.label, target, entry.depth});
    }
  }

  retainResolvedContents(document);

  if (document.contents.empty()) {
    document.contents = std::move(headingContents);

    retainResolvedContents(document);
  }

  if (document.blocks.empty()) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "MOBI contains no readable section content");
  }

  return document;
}
} // namespace reader::formats
