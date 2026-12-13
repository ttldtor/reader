// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"
#include "local_source.hpp"
#include "plain_text.hpp"

namespace reader::formats {
Document loadStandaloneMarkup(const std::filesystem::path &path, std::span<const std::uint8_t> bytes, BookFormat format,
                              const LoadOptions &options, const Limits &limits) {
  if (format != BookFormat::HTML && format != BookFormat::XHTML)
    throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "Expected standalone HTML or XHTML");

  Document document;

  document.format = format;

  const auto title = path.stem().u8string();

  document.title.assign(reinterpret_cast<const char *>(title.data()), title.size());

  LocalSource local(path, limits);
  BlockWriter writer(document, limits);
  auto markup = markupOptions(document, limits);

  local.reserveContent(bytes.size());
  markup.fragmentLinksOnly = true;
  markup.stylesheet = [&](std::string_view uri) {
    return local.stylesheet(uri);
  };

  // Image strings are deferred until the complete final text model is admitted.
  const auto image = [](std::string_view uri) {
    return std::string(uri);
  };

  if (format == BookFormat::HTML) {
    const auto decoded = decodeTextDetailed(bytes, options.textEncoding, limits, options.detection);
    const auto html = std::span(reinterpret_cast<const std::uint8_t *>(decoded.text.data()), decoded.text.size());

    local.reserveContent(decoded.text.size());
    document.textDecoding = decoded.info;
    appendHtml(html, writer, image, {}, markup);
  } else {
    appendXhtml(
      bytes, writer, image, {}, limits,
      [&](std::size_t decodedBytes) {
        local.reserveContent(decodedBytes);
      },
      markup);
  }

  if (document.blocks.empty()) {
    requireSize(1, limits.maxBlocks, "Standalone document blocks");
    document.blocks.emplace_back(Paragraph{});
  }

  local.resolveImages(document);

  return document;
}
} // namespace reader::formats
