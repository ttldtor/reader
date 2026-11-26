// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "document.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <string>

namespace reader {
struct RgbImage;

/** @brief Immutable logical page metadata; no pixels or encoded payload are retained. */
struct PageInfo {
  std::string id;                ///< Stable source-local identity used by reading positions.
  std::uintmax_t encodedBytes{}; ///< Known encoded image length; zero for directly rendered pages.
};

/** @brief Owning authored outline entry targeting a zero-based logical page. */
struct PageOutline {
  std::string title;  ///< UTF-8 display title.
  std::size_t page{}; ///< Valid page index in the source's page span.
  unsigned depth{};   ///< Hierarchical nesting depth.
};

/** @brief Synchronous borrowed admission callback invoked once before allocating RGB pixels.
 * The byte count is exactly width*height*3 for the returned RGB24 image. A rejected
 * admission throws and the provider must propagate it without allocating pixels.
 * The callback and any captures must not be retained beyond renderPage().
 */
using PagePixelAdmission = std::function<void(std::size_t)>;

/** @brief Immutable paged source with worker-side owning pixel results.
 * Metadata access is memory-only. Explicit opening may read/index source metadata;
 * renderPage performs any further source I/O, decode or native rendering. Distinct
 * calls may run concurrently, so implementations own or serialize their decoder state.
 */
class PageSource {
public:
  virtual ~PageSource() = default; ///< Release source-owned state on the final owner's thread.
  /** @return Canonical source path borrowed until this source is destroyed. */
  virtual const std::filesystem::path &sourcePath() const noexcept = 0;
  /** @return Owning-source UTF-8 display title borrowed until source destruction. */
  virtual const std::string &title() const noexcept = 0;
  /** @return Actual source format, independent of its filename extension. */
  virtual BookFormat format() const noexcept = 0;
  /** @return Nonempty immutable page descriptors borrowed while this source lives. */
  virtual std::span<const PageInfo> pages() const noexcept = 0;
  /** @return Stable metadata fingerprint for stale-position detection; not a cryptographic digest. */
  virtual std::uint64_t fingerprint() const noexcept = 0;

  /** @return Optional immutable authored outline, in presentation order, borrowed until destruction. */
  virtual std::span<const PageOutline> outline() const noexcept {
    return {};
  }

  /** @param index Zero-based logical page, checked before source I/O.
   * @param limits Independent encoded-image and decoded-pixel bounds.
   * @param admit Borrowed synchronous callback; invoke exactly once with required RGB24
   * bytes before allocating pixel storage. Propagate its failure without retaining it.
   * @param stop Cooperative cancellation; a codec or blocked OS call may not be interruptible.
   * @return Owning immutable RGB24 pixels. All decoder temporaries are retired before
   * return; the provider retains no owning pixel alias. Future pixel ownership flows
   * through the returned shared pointer, allowing the model to account final release.
   * Throws ReaderError for invalid input, source/decoder failure, limits or cancellation;
   * allocation failure remains std::bad_alloc. No terminal or model callback is invoked.
   */
  virtual std::shared_ptr<const RgbImage> renderPage(std::size_t index, const Limits &limits,
                                                     const PagePixelAdmission &admit,
                                                     std::stop_token stop = {}) const = 0;
};
} // namespace reader
