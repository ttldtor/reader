// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../formats/source_probe.hpp"
#include <reader/source_text.hpp>
#include <reader/text_file.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace reader {
namespace {
constexpr std::size_t MAX_FILE_PAGE_BYTES = 64 * 1024;
constexpr std::size_t MAX_CLASSIFICATION_BYTES = 4096;

bool hasTextSuffix(const std::filesystem::path &path) {
  auto extension = path.extension().u8string();

  std::ranges::transform(extension, extension.begin(), [](char8_t value) {
    return value >= u8'A' && value <= u8'Z' ? static_cast<char8_t>(value + (u8'a' - u8'A')) : value;
  });

  return extension == u8".txt" || extension == u8".text";
}

bool strongZipHeader(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);

  if (!input) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot open bounded text classification prefix");
  }

  std::array<char, 4> bytes{};

  input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));

  if (input.bad()) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot read bounded text classification prefix");
  }

  const std::string_view prefix(bytes.data(), static_cast<std::size_t>(input.gcount()));

  // ZIP role classification may legitimately be UNKNOWN for generic or broken
  // packages; their strong signatures still exclude the plain-text route.
  return prefix == std::string_view("PK\x03\x04", 4) || prefix == std::string_view("PK\x05\x06", 4) ||
         prefix == std::string_view("PK\x07\x08", 4);
}

[[noreturn]] void sourceFailure(const portals::DocumentError &error, const char *operation) {
  const auto code = error.code == portals::SourceError::NO_MEMORY || error.code == portals::SourceError::WOULD_BLOCK
                      ? ErrorCode::LIMIT_EXCEEDED
                      : ErrorCode::INVALID_DOCUMENT;

  throw TextFileSourceError(
    code, std::string(operation) + " (source error " + std::to_string(static_cast<int>(error.code)) + ")", error);
}

portals::DocumentDecoderOptions decoderOptions(const LoadOptions &load, const TextFileOptions &options) {
  using portals::DocumentEncoding;

  if (!options.pageBytes || options.pageBytes > MAX_FILE_PAGE_BYTES || !options.workBytes) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid bounded text page/work limits");
  }

  if (load.textMode != TextMode::AUTO && load.textMode != TextMode::LITERAL) {
    throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT,
                      "Large text files currently require literal text layout; reflow is not supported");
  }

  portals::DocumentDecoderOptions decoder;

  decoder.policy = portals::DocumentDecodePolicy::STRICT_MODE;
  decoder.rejectNul = true;
  decoder.workLimit = options.workBytes;

  switch (load.textEncoding) {
  case TextEncoding::AUTO:
  case TextEncoding::STRICT_AUTO:
    decoder.hint = DocumentEncoding::UTF8;
    break;
  case TextEncoding::UTF8:
    decoder.explicitEncoding = DocumentEncoding::UTF8;
    break;
  case TextEncoding::UTF16_LE:
    decoder.explicitEncoding = DocumentEncoding::UTF16LE;
    break;
  case TextEncoding::UTF16_BE:
    decoder.explicitEncoding = DocumentEncoding::UTF16BE;
    break;
  case TextEncoding::UTF32_LE:
    decoder.explicitEncoding = DocumentEncoding::UTF32LE;
    break;
  case TextEncoding::UTF32_BE:
    decoder.explicitEncoding = DocumentEncoding::UTF32BE;
    break;
  case TextEncoding::WINDOWS_1251:
    decoder.explicitEncoding = DocumentEncoding::WINDOWS1251;
    break;
  case TextEncoding::WINDOWS_1252:
    decoder.explicitEncoding = DocumentEncoding::WINDOWS1252;
    break;
  default:
    throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "This encoding is not supported by bounded large-file reading; "
                                                     "choose a supported Unicode or Windows-1251/1252 encoding");
  }

  return decoder;
}
} // namespace

bool isLargeTextFile(const std::filesystem::path &path, std::uint64_t eagerBytes) {
  return hasTextSuffix(path) && largeTextFileFormat(path, eagerBytes).has_value();
}

namespace {
enum class SourceDispatch {
  LARGE_ONLY,
  ALL_SOURCES
};

std::optional<BookFormat> classifiedTextFileFormat(const std::filesystem::path &path, std::uint64_t eagerBytes,
                                                   SourceDispatch dispatch) {
  const auto source = !sourceLanguageForPath(path).empty();

  if (!source && !hasTextSuffix(path)) {
    return std::nullopt;
  }

  std::error_code error;
  const auto bytes = std::filesystem::file_size(path, error);

  if (error) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot inspect bounded text source size");
  }

  if (bytes <= eagerBytes && (!source || dispatch == SourceDispatch::LARGE_ONLY)) {
    return std::nullopt;
  }

  if (strongZipHeader(path)) {
    return std::nullopt;
  }

  try {
    if (formats::detectSource(path, formats::PROBE_MAX_ENTRIES, MAX_CLASSIFICATION_BYTES, MAX_CLASSIFICATION_BYTES,
                              MAX_CLASSIFICATION_BYTES) == formats::SourceFormat::UNKNOWN) {
      return source ? BookFormat::SOURCE : BookFormat::TEXT;
    }

    return std::nullopt;
  } catch (const ReaderError &failure) {
    if (failure.code == ErrorCode::LIMIT_EXCEEDED) {
      // A package marker that exceeds this small classification allowance must
      // remain on the container path rather than expanding into a text probe.
      return std::nullopt;
    }

    throw;
  }
}

} // namespace

std::optional<BookFormat> largeTextFileFormat(const std::filesystem::path &path, std::uint64_t eagerBytes) {
  return classifiedTextFileFormat(path, eagerBytes, SourceDispatch::LARGE_ONLY);
}

std::optional<BookFormat> boundedTextFileFormat(const std::filesystem::path &path, std::uint64_t eagerBytes) {
  return classifiedTextFileFormat(path, eagerBytes, SourceDispatch::ALL_SOURCES);
}

TextFileSourceError::TextFileSourceError(ErrorCode category, std::string message, portals::DocumentError cause)
    : ReaderError(category, std::move(message)), cause(std::move(cause)) {
}

TextFileSource::TextFileSource(std::shared_ptr<portals::ByteDocumentSource> source,
                               portals::DocumentDecoderOptions decoder, TextEncoding requested)
    : source_(std::move(source)), decoder_(decoder), requested_(requested) {
}

TextFileSource TextFileSource::file(std::filesystem::path path, std::shared_ptr<portals::SourceBudget> budget,
                                    LoadOptions load, TextFileOptions options) {
  const auto decoder = reader::decoderOptions(load, options);
  auto provider = portals::FileDocumentProvider::create(std::move(path), options.pageBytes);

  if (!provider) {
    sourceFailure(provider.error(), "Cannot create bounded file provider");
  }

  auto source =
    portals::ByteDocumentSource::create(std::move(*provider), std::move(budget), {.maxPageBytes = options.pageBytes});

  if (!source) {
    sourceFailure(source.error(), "Cannot admit bounded text source");
  }

  return TextFileSource(std::move(*source), decoder, load.textEncoding);
}

TextFileSource TextFileSource::create(std::shared_ptr<portals::ByteDocumentProvider> provider,
                                      std::shared_ptr<portals::SourceBudget> budget, LoadOptions load,
                                      TextFileOptions options) {
  const auto decoder = reader::decoderOptions(load, options);
  auto source =
    portals::ByteDocumentSource::create(std::move(provider), std::move(budget), {.maxPageBytes = options.pageBytes});

  if (!source) {
    sourceFailure(source.error(), "Cannot admit bounded text source");
  }

  return TextFileSource(std::move(*source), decoder, load.textEncoding);
}

std::shared_ptr<portals::ByteDocumentSource> TextFileSource::source() const noexcept {
  return source_;
}

portals::DocumentDecoderOptions TextFileSource::decoderOptions() const noexcept {
  return decoder_;
}

TextEncoding TextFileSource::requestedEncoding() const noexcept {
  return requested_;
}
} // namespace reader
