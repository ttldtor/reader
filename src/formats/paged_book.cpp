// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/paged_book.hpp"
#include "source_probe.hpp"

#include <algorithm>

namespace reader {
namespace {
enum class NativeKind {
  NONE,
  PDF,
  DJVU
};

NativeKind nativeKind(const std::filesystem::path &path) {
  std::error_code error;

  if (std::filesystem::is_directory(path, error)) {
    return NativeKind::NONE;
  }

  auto suffix = path.extension().u8string();

  std::ranges::transform(suffix, suffix.begin(), [](char8_t ch) {
    return ch >= u8'A' && ch <= u8'Z' ? static_cast<char8_t>(ch + (u8'a' - u8'A')) : ch;
  });

  const auto hint = suffix == u8".pdf"                          ? NativeKind::PDF
                    : suffix == u8".djvu" || suffix == u8".djv" ? NativeKind::DJVU
                                                                : NativeKind::NONE;

  if (!std::filesystem::exists(path, error)) {
    return hint;
  }

  const auto detected = formats::detectSource(path);

  if (detected == formats::SourceFormat::PDF) {
    return NativeKind::PDF;
  }

  if (detected == formats::SourceFormat::DJVU) {
    return NativeKind::DJVU;
  }

  return detected == formats::SourceFormat::UNKNOWN ? hint : NativeKind::NONE;
}
} // namespace

bool isPagedPath(const std::filesystem::path &path) {
  return nativeKind(path) != NativeKind::NONE || isComicPath(path);
}

std::shared_ptr<const PageSource> openPagedBook(const std::filesystem::path &path, ComicLimits comics, PdfOptions pdf,
                                                DjvuOptions djvu) {
  switch (nativeKind(path)) {
  case NativeKind::PDF:
    return openPdf(path, pdf);
  case NativeKind::DJVU:
    return openDjvu(path, djvu);
  case NativeKind::NONE:
    return openComic(path, comics);
  }

  throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported fixed-page source");
}
} // namespace reader
