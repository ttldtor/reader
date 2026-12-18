// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"
#include "local_source.hpp"
#include "markdown.hpp"
#include "plain_text.hpp"
#include "reader/source_text.hpp"
#include "source_probe.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string_view>
#include <utility>

namespace reader {
namespace {
std::optional<BookFormat> extensionFormat(std::string_view extension) {
  constexpr std::pair<std::string_view, BookFormat> EXTENSION_FORMATS[]{
    {".fb2", BookFormat::FB2},           {".epub", BookFormat::EPUB},   {".zip", BookFormat::FB2_ZIP},
    {".chm", BookFormat::CHM},           {".doc", BookFormat::DOC},     {".rtf", BookFormat::RTF},
    {".odt", BookFormat::ODT},           {".docx", BookFormat::DOCX},   {".html", BookFormat::HTML},
    {".htm", BookFormat::HTML},          {".xhtml", BookFormat::XHTML}, {".md", BookFormat::MARKDOWN},
    {".markdown", BookFormat::MARKDOWN}, {".txt", BookFormat::TEXT},    {".text", BookFormat::TEXT},
    {".mobi", BookFormat::MOBI},         {".azw", BookFormat::MOBI},    {".azw3", BookFormat::MOBI}};

  for (const auto &[suffix, format] : EXTENSION_FORMATS) {
    if (extension == suffix) {
      return format;
    }
  }

  return {};
}

[[noreturn]] void unsupportedBook() {
  throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT,
                    "Supported local book extensions: .fb2, .fb2.zip, .epub, .mobi, .azw, .azw3, .txt, .text, "
                    ".md, .markdown, .html, .htm, .xhtml, .docx, .odt, .rtf, .doc, .chm; recognized standalone "
                    "source files are also supported");
}
} // namespace

Document loadBook(const std::filesystem::path &path, const Limits &limits) {
  return loadBook(path, limits, {});
}

Document loadBook(const std::filesystem::path &path, const Limits &limits, const LoadOptions &options) {
  auto extension = path.extension().string();

  std::ranges::transform(extension, extension.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });

  const auto hint = extensionFormat(extension);
  const auto sourceLanguage = sourceLanguageForPath(path);

  // Admit source size before the probe reads a directory or inflates a marker.
  std::error_code sourceError;
  const auto sourceBytes = std::filesystem::file_size(path, sourceError);
  if (sourceError) {
    if (!hint && sourceLanguage.empty()) {
      unsupportedBook();
    }

    throw ReaderError(ErrorCode::IO_ERROR, "Cannot inspect book source size");
  }
  if (sourceBytes > limits.maxFileBytes) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Book file exceeds the configured byte limit");
  }

  BookFormat format;
  const auto detected =
    formats::detectSource(path, formats::PROBE_MAX_ENTRIES, formats::PROBE_MAX_INDEX_BYTES, limits.maxExpandedBytes);

  if (detected == formats::SourceFormat::EPUB)
    format = BookFormat::EPUB;
  else if (detected == formats::SourceFormat::CHM)
    format = BookFormat::CHM;
  else if (detected == formats::SourceFormat::COMPOUND_FILE)
    format = BookFormat::DOC;
  else if (detected == formats::SourceFormat::DOCX)
    format = BookFormat::DOCX;
  else if (detected == formats::SourceFormat::ODT)
    format = BookFormat::ODT;
  else if (detected == formats::SourceFormat::FB2_ZIP)
    format = BookFormat::FB2_ZIP;
  else if (detected == formats::SourceFormat::FB2)
    format = BookFormat::FB2;
  else if (detected == formats::SourceFormat::RTF)
    format = BookFormat::RTF;
  else if (detected == formats::SourceFormat::MOBI)
    format = BookFormat::MOBI;
  else if (detected == formats::SourceFormat::ZIP_PACKAGE) {
    // An inconclusive OPC marker must not bypass the declared DOCX validator
    // or turn an invalid/macro-enabled document into an image-only comic.
    if (hint && *hint == BookFormat::DOCX) {
      format = BookFormat::DOCX;
    } else {
      throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported ZIP document package");
    }
  } else if (detected == formats::SourceFormat::ZIP_COMIC || detected == formats::SourceFormat::RAR_COMIC ||
             detected == formats::SourceFormat::SEVEN_ZIP_COMIC || detected == formats::SourceFormat::PDF ||
             detected == formats::SourceFormat::DJVU)
    throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "Fixed-page sources must be opened through the paged reader");
  else if (!sourceLanguage.empty())
    format = BookFormat::SOURCE;
  else if (hint)
    format = *hint;
  else
    unsupportedBook();

  Document document;

  auto bytes = formats::readFile(path, limits);

  try {
    if (format == BookFormat::FB2)
      document = formats::loadFb2(bytes, limits);
    else if (format == BookFormat::CHM)
      document = formats::loadChm(path, bytes, limits);
    else if (format == BookFormat::DOC)
      document = formats::loadDoc(bytes, limits);
    else if (format == BookFormat::RTF)
      document = formats::loadRtf(bytes, limits);
    else if (format == BookFormat::MOBI)
      document = formats::loadMobi(bytes, limits);
    else if (format == BookFormat::DOCX || format == BookFormat::ODT)
      document = formats::loadOfficeBook(std::move(bytes), format, limits);
    else if (format == BookFormat::HTML || format == BookFormat::XHTML)
      document = formats::loadStandaloneMarkup(path, bytes, format, options, limits);
    else if (format == BookFormat::MARKDOWN) {
      const auto decoded = formats::decodeTextDetailed(bytes, options.textEncoding, limits, options.detection);
      const auto &text = decoded.text;

      document = formats::loadMarkdown(text, limits);
      document.textDecoding = decoded.info;

      const auto codec = decoded.info.encoding;
      const bool mappedCodec = codec == TextEncoding::UTF8 || codec == TextEncoding::UTF16_LE ||
                               codec == TextEncoding::UTF16_BE || codec == TextEncoding::UTF32_LE ||
                               codec == TextEncoding::UTF32_BE || codec == TextEncoding::WINDOWS_1251 ||
                               codec == TextEncoding::WINDOWS_1252;
      if (mappedCodec) {
        // Parser coordinates refer to normalized UTF-8. Translate retained starts
        // back to original bytes once, while both validated buffers are available.
        std::vector<std::uint64_t *> starts;
        for (auto &block : document.blocks)
          if (auto *paragraph = std::get_if<Paragraph>(&block); paragraph && paragraph->sourceByteOffset)
            starts.push_back(&*paragraph->sourceByteOffset);
        std::ranges::sort(starts, {}, [](const auto *offset) {
          return *offset;
        });
        std::size_t raw{};
        const bool utf16 = codec == TextEncoding::UTF16_LE || codec == TextEncoding::UTF16_BE;
        const bool utf32 = codec == TextEncoding::UTF32_LE || codec == TextEncoding::UTF32_BE;
        const auto width = utf32 ? 4u : utf16 ? 2u : 1u;
        if (bytes.size() >= 4 && ((bytes[0] == 0xff && bytes[1] == 0xfe && bytes[2] == 0 && bytes[3] == 0) ||
                                  (bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0xfe && bytes[3] == 0xff)))
          raw = 4;
        else if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
          raw = 3;
        else if (bytes.size() >= 2 &&
                 ((bytes[0] == 0xff && bytes[1] == 0xfe) || (bytes[0] == 0xfe && bytes[1] == 0xff)))
          raw = 2;
        std::size_t target{};
        for (std::size_t at = 0; at < text.size();) {
          while (target < starts.size() && *starts[target] <= at)
            *starts[target++] = raw;
          const auto lead = static_cast<unsigned char>(text[at]);
          const auto count = lead < 0x80 ? 1u : lead < 0xe0 ? 2u : lead < 0xf0 ? 3u : 4u;
          const auto newlineByte = codec == TextEncoding::UTF16_BE ? 1u : codec == TextEncoding::UTF32_BE ? 3u : 0u;
          const bool cr = text[at] == '\n' && raw + newlineByte < bytes.size() && bytes[raw + newlineByte] == '\r';
          raw += codec == TextEncoding::UTF8 ? count : utf16 && count == 4 ? 4u : width;
          if (cr && raw + newlineByte < bytes.size() && bytes[raw + newlineByte] == '\n')
            raw += width;
          at += count;
        }
        while (target < starts.size())
          *starts[target++] = bytes.size();

      } else {
        // Bounded source viewing cannot decode these codecs yet. Do not retain
        // normalized UTF-8 coordinates under the original-byte metadata contract.
        for (auto &block : document.blocks)
          if (auto *paragraph = std::get_if<Paragraph>(&block))
            paragraph->sourceByteOffset.reset();
      }

      formats::LocalSource local(path, limits);

      local.reserveContent(text.size());
      local.resolveImages(document);
    } else if (format == BookFormat::TEXT)
      document = formats::loadText(bytes, options, limits);
    else if (format == BookFormat::SOURCE)
      document = loadSourceText(bytes, options, limits, sourceLanguage);
    else
      document = formats::loadArchive(std::move(bytes), format, limits);
  } catch (const TextEncodingError &error) {
    // Only standalone text encodings can be selected by the reader. A renamed
    // container may internally decode text, but retrying its outer file under
    // another standalone encoding would not repair the container.
    if (format == BookFormat::TEXT || format == BookFormat::MARKDOWN || format == BookFormat::HTML ||
        format == BookFormat::SOURCE)
      throw;

    throw ReaderError(error.code, error.what());
  }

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
  case BookFormat::CBR:
    return "CBR";
  case BookFormat::CB7:
    return "CB7";
  case BookFormat::CHM:
    return "CHM";
  case BookFormat::DOC:
    return "DOC";
  case BookFormat::DJVU:
    return "DjVu";
  case BookFormat::PDF:
    return "PDF";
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
  case BookFormat::SOURCE:
    return "Source";
  case BookFormat::CSV:
    return "CSV";
  case BookFormat::TSV:
    return "TSV";
  }

  return "Unknown";
}
} // namespace reader
