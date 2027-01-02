// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <reader/image.hpp>
#include <reader/page_view.hpp>
#include <reader/portals_page.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

namespace reader {
namespace {
using namespace portals;
constexpr std::size_t PAGE_OWNER_BYTES = 4096;

struct DecodedOwner {
  SourceCredit credit;
  SourceCredit cacheCredit;
  std::shared_ptr<const RgbImage> pixels;
};

class PageProvider final : public ImageViewportProvider {
public:
  PageProvider(SourceCredit credit, std::shared_ptr<const PageSource> book, std::size_t page,
               std::shared_ptr<SourceBudget> root, std::shared_ptr<RasterContext> raster, Limits limits,
               std::shared_ptr<SourceBudget> decodedBudget, PortalsPagePresentation presentation)
      : credit_(std::move(credit)), book_(std::move(book)), page_(page), root_(std::move(root)),
        raster_(std::move(raster)), limits_(limits), decodedBudget_(std::move(decodedBudget)),
        presentation_(presentation) {
  }

  std::shared_ptr<SourceBudget> budget() const noexcept override {
    return root_;
  }

  std::expected<ImageViewportMetadata, SourceError> metadata(std::uint64_t revision, std::stop_token stop) override {
    if (revision != 1) {
      return std::unexpected(SourceError::REVISION_CHANGED);
    }
    if (stop.stop_requested()) {
      return std::unexpected(SourceError::CANCELLED);
    }
    if (!book_) {
      return ImageViewportMetadata{1, {1, 1}};
    }
    auto ready = ensureDecoded(stop);
    if (!ready) {
      return std::unexpected(ready.error());
    }
    if (!presentation_.twoPages) {
      return ImageViewportMetadata{1, {decoded_[0]->size.width, decoded_[0]->size.height}};
    }

    try {
      const auto spread = pageSpreadGeometry(
        decoded_[0]->size, decoded_[1] ? std::optional(decoded_[1]->size) : std::nullopt, presentation_.gutterPixels);

      return ImageViewportMetadata{1, {spread.extent.width, spread.extent.height}};
    } catch (const ReaderError &) {
      return std::unexpected(SourceError::PAGE_TOO_LARGE);
    }
  }

  std::expected<ImageViewportSample, SourceError> sample(const ImageViewportSampleRequest &request,
                                                         std::stop_token stop) override {
    auto info = metadata(request.revision, stop);
    if (!info) {
      return std::unexpected(info.error());
    }
    if (info->originalExtent != request.originalExtent) {
      return std::unexpected(SourceError::REVISION_CHANGED);
    }
    if (!book_) {
      auto blank = raster_->makeBuffer({request.crop.width, request.crop.height});
      if (!blank) {
        return std::unexpected(SourceError::WOULD_BLOCK);
      }
      auto image = std::move(*blank).seal();
      if (!image) {
        return std::unexpected(SourceError::CLOSED);
      }
      return ImageViewportSample{1, std::move(*image)};
    }
    if (request.crop.width <= 0 || request.crop.height <= 0 ||
        static_cast<std::size_t>(request.crop.width) >
          std::numeric_limits<std::size_t>::max() / static_cast<std::size_t>(request.crop.height) / 3) {
      return std::unexpected(SourceError::INVALID_ARGUMENT);
    }
    try {
      // The SDK serializes samples per source. Only reuse rows from this
      // immutable page and presentation at exactly the same sampling scale.
      auto previous = std::exchange(previous_, {});

      if (previous.image.valid() && previous.request.scaledExtent == request.scaledExtent &&
          previous.request.crop.x == request.crop.x && previous.request.crop.width == request.crop.width &&
          previous.request.crop.height == request.crop.height) {
        const auto shift = request.crop.y - previous.request.crop.y;

        if (shift && std::abs(shift) < request.crop.height) {
          auto next = scroll(request, previous.image, shift, stop);

          if (next || next.error() != SourceError::WOULD_BLOCK) {
            return next;
          }
        }
      }

      // Release the cache alias before the ordinary allocation path. A small
      // raster domain may admit just one frame once its consumer releases it.
      previous = {};

      return fullSample(request, stop);
    } catch (const std::bad_alloc &) {
      return std::unexpected(SourceError::NO_MEMORY);
    } catch (const ReaderError &) {
      return std::unexpected(SourceError::INVALID_REPLY);
    }
  }

private:
  struct PreviousTile {
    ImageViewportSampleRequest request;
    RasterImage image;
  };

  using Sample = std::expected<ImageViewportSample, SourceError>;

  std::expected<SourceCredit, SourceError> reserveRows(int width, int rows) const {
    const auto bytes = static_cast<std::size_t>(width) * rows * 3;
    const auto buffers = presentation_.twoPages ? std::size_t{2} : std::size_t{1};

    if (bytes > (std::numeric_limits<std::size_t>::max() - PAGE_OWNER_BYTES) / buffers) {
      return std::unexpected(SourceError::PAGE_TOO_LARGE);
    }

    return root_->reserve({bytes * buffers + PAGE_OWNER_BYTES});
  }

  RgbImage sampleRows(const ImageViewportSampleRequest &request, int firstY, int rows) const {
    const PixelSize scaled{request.scaledExtent.width, request.scaledExtent.height};
    const PixelSize visible{request.crop.width, rows};

    if (presentation_.twoPages) {
      return pageSpreadCrop(*decoded_[0], decoded_[1].get(), scaled, request.crop.x, firstY, visible,
                            presentation_.gutterPixels, presentation_.background);
    }

    return scaleCrop(*decoded_[0], scaled, request.crop.x, firstY, visible);
  }

  Sample publish(const ImageViewportSampleRequest &request, RasterImage image, std::stop_token stop) {
    if (stop.stop_requested()) {
      return std::unexpected(SourceError::CANCELLED);
    }

    if (request.scaledExtent.height > request.crop.height) {
      // One shared handle, with all storage still charged to the raster domain.
      previous_ = {request, image};
    }

    return ImageViewportSample{request.revision, std::move(image)};
  }

  Sample fullSample(const ImageViewportSampleRequest &request, std::stop_token stop) {
    const auto &area = request.crop;
    auto work = reserveRows(area.width, area.height);

    if (!work) {
      return std::unexpected(work.error());
    }

    const auto crop = sampleRows(request, area.y, area.height);

    if (stop.stop_requested()) {
      return std::unexpected(SourceError::CANCELLED);
    }

    auto result = raster_->copyRgb({{area.width, area.height}, static_cast<std::size_t>(area.width) * 3, crop.pixels});

    if (!result) {
      return std::unexpected(SourceError::WOULD_BLOCK);
    }

    return publish(request, std::move(*result), stop);
  }

  Sample scroll(const ImageViewportSampleRequest &request, const RasterImage &previous, int shift,
                std::stop_token stop) {
    const auto &area = request.crop;
    const auto rows = std::abs(shift);
    auto work = reserveRows(area.width, rows);

    if (!work) {
      return std::unexpected(work.error());
    }

    auto buffer = raster_->makeBuffer({area.width, area.height});

    if (!buffer) {
      return std::unexpected(SourceError::WOULD_BLOCK);
    }

    const auto keep = area.height - rows;
    const auto firstY = shift > 0 ? area.y + keep : area.y;
    const auto strip = sampleRows(request, firstY, rows);

    if (stop.stop_requested()) {
      return std::unexpected(SourceError::CANCELLED);
    }

    const auto stride = previous.stride();
    const auto keptBytes = stride * keep;
    const auto newBytes = stride * rows;
    const auto output = buffer->pixels();
    const auto input = previous.pixels();

    std::memcpy(output.data() + (shift > 0 ? 0 : newBytes), input.data() + (shift > 0 ? newBytes : 0), keptBytes);
    std::memcpy(output.data() + (shift > 0 ? keptBytes : 0), strip.pixels.data(), newBytes);

    auto image = std::move(*buffer).seal();

    if (!image) {
      return std::unexpected(SourceError::CLOSED);
    }

    return publish(request, std::move(*image), stop);
  }

  std::expected<void, SourceError> ensureDecoded(std::stop_token stop) {
    const auto count = presentation_.twoPages && page_ + 1 < book_->pages().size() ? std::size_t{2} : std::size_t{1};

    for (std::size_t slot = 0; slot < count; ++slot) {
      auto ready = decodePage(slot, stop);

      if (!ready) {
        if (presentation_.twoPages) {
          // Do not pin a partial spread while waiting for the second page's credit.
          decoded_ = {};
        }

        return ready;
      }
    }

    return {};
  }

  std::expected<void, SourceError> decodePage(std::size_t slot, std::stop_token stop) {
    if (decoded_[slot]) {
      return {};
    }
    try {
      SourceCredit pixelsCredit;
      SourceCredit cacheCredit;
      bool admitted{};
      auto pixels = book_->renderPage(
        page_ + slot, limits_,
        [&](std::size_t bytes) {
          if (admitted || bytes > std::numeric_limits<std::size_t>::max() - PAGE_OWNER_BYTES) {
            throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid page pixel admission");
          }
          knownBytes_[slot] = bytes;

          if (presentation_.twoPages && decodedBudget_) {
            const auto capacity = decodedBudget_->options().maxBytes;
            const auto available =
              capacity > SourceBudget::ROOT_METADATA_BYTES ? capacity - SourceBudget::ROOT_METADATA_BYTES : 0;
            const auto other = knownBytes_[1 - slot];

            if (other > available || bytes > available - other) {
              throw SourceError::PAGE_TOO_LARGE;
            }
          }

          auto credit = root_->reserve({bytes + PAGE_OWNER_BYTES});
          if (!credit) {
            throw credit.error();
          }
          pixelsCredit = std::move(*credit);
          if (decodedBudget_) {
            auto cached = decodedBudget_->reserve({bytes});
            if (!cached) {
              throw cached.error();
            }
            cacheCredit = std::move(*cached);
          }
          admitted = true;
        },
        stop);
      if (!admitted || !pixels || pixels->pixels.size() > pixelsCredit.usage().bytes - PAGE_OWNER_BYTES ||
          pixels->pixels.capacity() > pixelsCredit.usage().bytes - PAGE_OWNER_BYTES || pixels->size.width <= 0 ||
          pixels->size.height <= 0 ||
          static_cast<std::size_t>(pixels->size.width) >
            std::numeric_limits<std::size_t>::max() / static_cast<std::size_t>(pixels->size.height) / 3 ||
          pixels->pixels.size() != static_cast<std::size_t>(pixels->size.width) * pixels->size.height * 3) {
        return std::unexpected(SourceError::INVALID_REPLY);
      }
      if (stop.stop_requested()) {
        return std::unexpected(SourceError::CANCELLED);
      }
      auto owner = std::make_shared<DecodedOwner>(std::move(pixelsCredit), std::move(cacheCredit), std::move(pixels));
      decoded_[slot] = std::shared_ptr<const RgbImage>(owner, owner->pixels.get());
      return {};
    } catch (SourceError error) {
      return std::unexpected(error);
    } catch (const std::bad_alloc &) {
      return std::unexpected(SourceError::NO_MEMORY);
    } catch (const ReaderError &) {
      return std::unexpected(stop.stop_requested() ? SourceError::CANCELLED : SourceError::IO_ERROR);
    }
  }

  SourceCredit credit_;
  std::shared_ptr<const PageSource> book_;
  std::size_t page_{};
  std::shared_ptr<SourceBudget> root_;
  std::shared_ptr<RasterContext> raster_;
  Limits limits_;
  std::shared_ptr<SourceBudget> decodedBudget_;
  PortalsPagePresentation presentation_;
  std::array<std::shared_ptr<const RgbImage>, 2> decoded_;
  std::array<std::size_t, 2> knownBytes_{};
  PreviousTile previous_;
};
} // namespace

std::expected<std::shared_ptr<ImageViewportSource>, SourceError>
createPortalsPage(std::shared_ptr<const PageSource> book, std::size_t page, std::shared_ptr<SourceBudget> budget,
                  std::shared_ptr<RasterContext> raster, Limits limits, ImageViewportSourceOptions options,
                  std::shared_ptr<SourceBudget> decodedBudget, PortalsPagePresentation presentation) {
  if (!budget || !raster || !raster->domainId() || (book && page >= book->pages().size()) || (!book && page) ||
      presentation.gutterPixels < 0) {
    return std::unexpected(SourceError::INVALID_ARGUMENT);
  }
  auto credit = budget->reserve({PAGE_OWNER_BYTES});
  if (!credit) {
    return std::unexpected(credit.error());
  }
  try {
    auto provider = std::make_shared<PageProvider>(std::move(*credit), std::move(book), page, budget, raster, limits,
                                                   std::move(decodedBudget), presentation);
    return ImageViewportSource::create(std::move(provider), std::move(budget), raster->domainId(), options);
  } catch (const std::bad_alloc &) {
    return std::unexpected(SourceError::NO_MEMORY);
  }
}
} // namespace reader
