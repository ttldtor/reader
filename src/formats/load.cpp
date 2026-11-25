// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"
#include "local_source.hpp"
#include "markdown.hpp"
#include "plain_text.hpp"

#include <algorithm>
#include <cctype>

namespace reader {
Document loadBook(const std::filesystem::path &path, const Limits &limits) {
  return loadBook(path, limits, {});
}

Document loadBook(const std::filesystem::path &path, const Limits &limits, const LoadOptions &options) {
  auto extension = path.extension().string();

  std::ranges::transform(extension, extension.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });

  BookFormat format;

  if (extension == ".fb2")
    format = BookFormat::FB2;
  else if (extension == ".epub")
    format = BookFormat::EPUB;
  else if (extension == ".zip")
    format = BookFormat::FB2_ZIP;
  else if (extension == ".rtf")
    format = BookFormat::RTF;
  else if (extension == ".odt")
    format = BookFormat::ODT;
  else if (extension == ".docx")
    format = BookFormat::DOCX;
  else if (extension == ".html" || extension == ".htm")
    format = BookFormat::HTML;
  else if (extension == ".xhtml")
    format = BookFormat::XHTML;
  else if (extension == ".md" || extension == ".markdown")
    format = BookFormat::MARKDOWN;
  else if (extension == ".txt" || extension == ".text")
    format = BookFormat::TEXT;
  else if (extension == ".mobi" || extension == ".azw" || extension == ".azw3")
    format = BookFormat::MOBI;
  else
    throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT,
                      "Supported local book extensions: .fb2, .fb2.zip, .epub, .mobi, .azw, .azw3, .txt, .text, "
                      ".md, .markdown, .html, .htm, .xhtml, .docx, .odt, .rtf");

  Document document;

  auto bytes = formats::readFile(path, limits);

  if (format == BookFormat::FB2)
    document = formats::loadFb2(bytes, limits);
  else if (format == BookFormat::RTF)
    document = formats::loadRtf(bytes, limits);
  else if (format == BookFormat::MOBI)
    document = formats::loadMobi(bytes, limits);
  else if (format == BookFormat::DOCX || format == BookFormat::ODT)
    document = formats::loadOfficeBook(std::move(bytes), format, limits);
  else if (format == BookFormat::HTML || format == BookFormat::XHTML)
    document = formats::loadStandaloneMarkup(path, bytes, format, options, limits);
  else if (format == BookFormat::MARKDOWN) {
    const auto text = formats::decodeText(bytes, options.textEncoding, limits);

    document = formats::loadMarkdown(text, limits);

    formats::LocalSource local(path, limits);

    local.reserveContent(text.size());
    local.resolveImages(document);
  } else if (format == BookFormat::TEXT)
    document = formats::loadText(bytes, options, limits);
  else
    document = formats::loadArchive(std::move(bytes), format, limits);

  formats::resolveBookLinks(document);

  document.source = path;
  document.format = format;

  if (document.title.empty()) {
    const auto title = path.stem().u8string();

    document.title.assign(reinterpret_cast<const char *>(title.data()), title.size());
  }

  return document;
}

std::string_view formatName(BookFormat format) noexcept {
  switch (format) {
  case BookFormat::FB2:
    return "FB2";
  case BookFormat::FB2_ZIP:
    return "FB2.ZIP";
  case BookFormat::EPUB:
    return "EPUB";
  case BookFormat::CBZ:
    return "CBZ";
  case BookFormat::IMAGE_FOLDER:
    return "Image folder";
  case BookFormat::MOBI:
    return "MOBI";
  case BookFormat::TEXT:
    return "TXT";
  case BookFormat::MARKDOWN:
    return "Markdown";
  case BookFormat::HTML:
    return "HTML";
  case BookFormat::XHTML:
    return "XHTML";
  case BookFormat::RTF:
    return "RTF";
  case BookFormat::ODT:
    return "ODT";
  case BookFormat::DOCX:
    return "DOCX";
  }

  return "Unknown";
}
} // namespace reader
