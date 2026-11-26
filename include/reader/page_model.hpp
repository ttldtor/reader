// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "comic.hpp"
#include "image.hpp"
#include "page_source.hpp"

#include <memory>
#include <portals/widget.hpp>
#include <string_view>

namespace portals {
class BackgroundExecutor;
}

namespace reader {
/** @brief Observable readiness for the latest explicitly requested logical page. */
enum class PageLoadState {
  PENDING,
  READY,
  FAILED
};

/** @brief Bounds for source-resolution RGB ownership, independent of archive and decoder scratch bytes. */
struct PageModelOptions {
  Limits imageLimits{};                           ///< Encoded-image and pixel bounds applied by ImageStore.
  std::size_t maxDecodedBytes{128 * 1024 * 1024}; ///< Positive RGB reservation cap, including externally pinned images.
  std::size_t cachePages{3};                      ///< Positive maximum number of strongly cached ready pages.
};

/** @brief UI-owned finite Portals model with worker-loaded immutable source-resolution pages.
 * The tree, context and borrowed executor must outlive this object. Construct, request,
 * service, close and destroy on the UI thread outside a tree frame. The executor host
 * retires UI models before stopping/joining its pool. No file I/O or decoding occurs
 * in model snapshot reads, service, or view paint. Loading is cooperative; a blocked
 * operating-system read cannot be forcibly interrupted by this adapter.
 *
 * Zoom/crop is a view concern: ready pixels never change within this source's data
 * revision. Cached images remain charged until their final owner is released, even
 * after eviction or model closure. Decoder scratch and encoded input have separate
 * limits; maxDecodedBytes is not a total process-RSS cap. Allocation failures in
 * construction/request/service remain std::bad_alloc.
 */
class PageModel {
public:
  /** @param tree UI tree owning the model endpoints.
   * @param context Live long-lived widget receiving model invalidation.
   * @param executor Borrowed worker service, outliving this model and its final UI retirement.
   * @param source Non-null immutable nonempty page index; worker-safe reads own their results.
   * @param options Positive cache/count and image bounds.
   * Throws ReaderError on invalid input/model setup; allocation failure remains std::bad_alloc.
   */
  PageModel(portals::WidgetTree &tree, portals::Node<portals::Widget> context, portals::BackgroundExecutor &executor,
            std::shared_ptr<const PageSource> source, PageModelOptions options = {});
  ~PageModel(); ///< Retire requests on UI; never stop or join the borrowed executor.
  PageModel(const PageModel &) = delete;
  PageModel &operator=(const PageModel &) = delete;

  /** @param index Zero-based logical page, validated before changing the current intent.
   * Replaces older work without waiting; repeating a ready/pending intent is a no-op.
   * Repeating a failed intent retries. Throws ReaderError for invalid index,
   * closed state, or terminal model/admission failure.
   */
  void request(std::size_t index);
  /** @return Whether readiness, image or error presentation changed since the previous service.
   * Call between frames after scheduler dispatch. Retries retained admission and samples
   * one model pin; never dispatches the scheduler or performs domain I/O itself.
   * Throws ReaderError for terminal model/admission/delivery failures; a failed model
   * completion application is sticky and requires recreating this controller.
   */
  bool service();
  /** @return Current latest-intent readiness; no work or I/O is initiated. */
  PageLoadState state() const noexcept;
  /** @return Latest requested zero-based page index (zero before the first request). */
  std::size_t pageIndex() const noexcept;
  /** @return Borrowed diagnostic until request/service/close or destruction; empty outside FAILED. */
  std::string_view error() const noexcept;
  /** @return Owning immutable source pixels only when READY; retained owners survive eviction/close. */
  std::shared_ptr<const RgbImage> image() const noexcept;
  /** @return Current reserved/retained RGB byte charge, including old external image pins. */
  std::size_t chargedBytes() const noexcept;
  /** @brief Cancel and retire the latest work on UI; idempotent, with no worker join.
   * Cache retirement may release unpinned pixel storage on the caller's thread.
   */
  void close() noexcept;

private:
  struct State;
  std::unique_ptr<State> state_;
};
} // namespace reader
