// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/paged_book.hpp"
#include "source_probe.hpp"

#include <algorithm>

namespace reader {
namespace {
bool pdfPath(const std::filesystem::path &path) {
  std::error_code error;

  if (std::filesystem::is_directory(path, error)) {
    return false;
  }

  auto suffix = path.extension().u8string();

  std::ranges::transform(suffix, suffix.begin(), [](char8_t ch) {
    return ch >= u8'A' && ch <= u8'Z' ? static_cast<char8_t>(ch + (u8'a' - u8'A')) : ch;
  });

  if (!std::filesystem::exists(path, error)) {
    return suffix == u8".pdf";
  }

  const auto detected = formats::detectSource(path);

  return detected == formats::SourceFormat::PDF || (detected == formats::SourceFormat::UNKNOWN && suffix == u8".pdf");
}
} // namespace

bool isPagedPath(const std::filesystem::path &path) {
  return pdfPath(path) || isComicPath(path);
}

std::shared_ptr<const PageSource> openPagedBook(const std::filesystem::path &path, ComicLimits comics, PdfOptions pdf) {
  return pdfPath(path) ? openPdf(path, pdf) : openComic(path, comics);
}
} // namespace reader
