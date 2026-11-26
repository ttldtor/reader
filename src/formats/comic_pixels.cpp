// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/comic.hpp"
#include "reader/image.hpp"

#include <limits>

namespace reader {
namespace {
void checkStop(std::stop_token stop) {
  if (stop.stop_requested()) {
    throw ReaderError(ErrorCode::IO_ERROR, "Comic page load cancelled");
  }
}
} // namespace

BookFormat ComicSource::format() const noexcept {
  switch (kind()) {
  case ComicKind::CBZ:
    return BookFormat::CBZ;
  case ComicKind::CBR:
    return BookFormat::CBR;
  case ComicKind::CB7:
    return BookFormat::CB7;
  case ComicKind::DIRECTORY:
    return BookFormat::IMAGE_FOLDER;
  }

  return BookFormat::IMAGE_FOLDER;
}

std::shared_ptr<const RgbImage> ComicSource::renderPage(std::size_t index, const Limits &limits,
                                                        const PagePixelAdmission &admit, std::stop_token stop) const {
  checkStop(stop);

  if (index >= pages().size()) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Comic page index is out of range");
  }

  if (pages()[index].encodedBytes > limits.maxImageBytes) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Comic page exceeds the decoder encoded-byte limit");
  }

  auto document = std::make_shared<Document>();
  auto encoded = readPage(index, stop);

  checkStop(stop);
  document->resources.emplace("page", Resource{std::move(encoded), {}});

  ImageStore images(document, limits);
  const auto size = images.size("page");
  const auto width = static_cast<std::size_t>(size.width);
  const auto height = static_cast<std::size_t>(size.height);

  if (size.width <= 0 || size.height <= 0 || width > std::numeric_limits<std::size_t>::max() / height / 3) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Comic page has invalid RGB dimensions");
  }

  checkStop(stop);
  admit(width * height * 3);

  auto pixels = images.decode("page");

  checkStop(stop);

  return pixels;
}
} // namespace reader
