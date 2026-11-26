// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/page_model.hpp"

#include <algorithm>
#include <atomic>
#include <limits>
#include <mutex>
#include <optional>
#include <portals/background.hpp>
#include <portals/model.hpp>
#include <unordered_map>
#include <utility>

namespace reader {
namespace {
constexpr std::uint64_t SOURCE_REVISION = 1;
constexpr std::size_t MAX_MODEL_WORK = 4;

[[noreturn]] void modelFailure(std::string_view operation, portals::TreeError error) {
  throw ReaderError(ErrorCode::IO_ERROR,
                    std::string(operation) + " (kind " + std::to_string(static_cast<int>(error)) + ")");
}

struct LoadedPage {
  std::size_t index{};
  std::shared_ptr<const RgbImage> image;
};

// All rows are immutable after construction. Different range completions for the
// same source revision contain the same original pixels, independent of view zoom.
class PageSnapshot final : public portals::ModelSnapshot<LoadedPage> {
public:
  explicit PageSnapshot(std::size_t pages) : ModelSnapshot(SOURCE_REVISION, pages) {
  }

  PageSnapshot(std::size_t pages, std::size_t index, std::shared_ptr<const RgbImage> image)
      : ModelSnapshot(SOURCE_REVISION, pages), index_(index),
        row_{{index + 1, SOURCE_REVISION}, {index, std::move(image)}} {
  }

  PageSnapshot(std::size_t pages, std::size_t index, std::string error)
      : ModelSnapshot(SOURCE_REVISION, pages), index_(index),
        error_(error.empty() ? "Could not load comic page" : std::move(error)) {
  }

  portals::ModelRows<LoadedPage> read(portals::RowRange range) const override {
    if (range.count == 0) {
      return {portals::RangeState::READY, {}, {}};
    }

    if (!index_ || range.first != *index_ || range.count != 1) {
      return {};
    }

    if (!error_.empty()) {
      return {portals::RangeState::FAILED, {}, error_};
    }

    return {portals::RangeState::READY, {&row_, 1}, {}};
  }

private:
  std::optional<std::size_t> index_;
  portals::ModelRow<LoadedPage> row_{};
  std::string error_;
};

struct PixelBudget {
  explicit PixelBudget(std::size_t maximum) : maximum(maximum) {
  }

  bool acquire(std::size_t bytes) noexcept {
    auto previous = charged.load();

    for (;;) {
      if (bytes > maximum || previous > maximum - bytes) {
        return false;
      }

      if (charged.compare_exchange_weak(previous, previous + bytes)) {
        return true;
      }
    }
  }

  void release(std::size_t bytes) noexcept {
    charged.fetch_sub(bytes);
  }

  const std::size_t maximum;
  std::atomic<std::size_t> charged{};
};

class PixelReservation {
public:
  explicit PixelReservation(std::shared_ptr<PixelBudget> budget) : budget_(std::move(budget)) {
  }

  ~PixelReservation() {
    if (bytes_ != 0) {
      budget_->release(bytes_);
    }
  }

  bool grow(std::size_t bytes) noexcept {
    if (!budget_->acquire(bytes)) {
      return false;
    }

    bytes_ += bytes;

    return true;
  }

  std::size_t transfer() noexcept {
    return std::exchange(bytes_, 0);
  }

private:
  std::shared_ptr<PixelBudget> budget_;
  std::size_t bytes_{};
};

struct ChargedImage {
  std::shared_ptr<const RgbImage> image;
  std::shared_ptr<PixelBudget> budget;
  std::size_t bytes{};

  ~ChargedImage() {
    // Free actual pixel storage before allowing another reservation to reuse its charge.
    image.reset();
    budget->release(bytes);
  }
};

class PageCache {
public:
  PageCache(std::size_t pages, std::size_t bytes) : budget(std::make_shared<PixelBudget>(bytes)), maxPages_(pages) {
  }

  std::shared_ptr<const RgbImage> find(std::size_t index) {
    const std::lock_guard lock(mutex_);
    const auto found = pages_.find(index);

    if (retired_ || found == pages_.end()) {
      return {};
    }

    found->second.used = ++clock_;

    return found->second.image;
  }

  bool reserve(PixelReservation &reservation, std::size_t bytes) {
    const std::lock_guard lock(mutex_);

    if (retired_) {
      return false;
    }

    while (!reservation.grow(bytes)) {
      if (pages_.empty()) {
        return false;
      }

      evictOne();
    }

    return true;
  }

  void put(std::size_t index, std::shared_ptr<const RgbImage> image) {
    const std::lock_guard lock(mutex_);

    if (retired_) {
      return;
    }

    while (pages_.size() >= maxPages_ && !pages_.contains(index)) {
      evictOne();
    }

    pages_.insert_or_assign(index, Entry{std::move(image), ++clock_});
  }

  void clear() noexcept {
    const std::lock_guard lock(mutex_);
    retired_ = true;
    pages_.clear();
  }

  const std::shared_ptr<PixelBudget> budget;

private:
  struct Entry {
    std::shared_ptr<const RgbImage> image;
    std::uint64_t used{};
  };

  void evictOne() {
    const auto oldest = std::min_element(pages_.begin(), pages_.end(), [](const auto &left, const auto &right) {
      return left.second.used < right.second.used;
    });

    pages_.erase(oldest);
  }

  const std::size_t maxPages_;
  std::mutex mutex_;
  std::unordered_map<std::size_t, Entry> pages_;
  std::uint64_t clock_{};
  bool retired_{};
};

std::shared_ptr<const RgbImage> loadPixels(const PageSource &source, std::size_t index, const PageModelOptions &options,
                                           const std::shared_ptr<PageCache> &cache, std::stop_token stop) {
  if (auto image = cache->find(index)) {
    return image;
  }

  if (source.pages()[index].encodedBytes > options.imageLimits.maxImageBytes) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Comic page exceeds the decoder encoded-byte limit");
  }

  // Declare the lease first: on failure all decoder/document locals are destroyed
  // before the reservation is released. Cache eviction never uncharges external pins.
  PixelReservation reservation(cache->budget);
  std::shared_ptr<const RgbImage> image;

  std::size_t expected{};
  bool admitted{};

  image = source.renderPage(
    index, options.imageLimits,
    [&](std::size_t bytes) {
      if (admitted || bytes == 0 || bytes % 3 != 0) {
        throw ReaderError(ErrorCode::INVALID_IMAGE, "Page renderer must admit exactly one positive RGB image");
      }

      admitted = true;

      if (bytes / 3 > options.imageLimits.maxImagePixels) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Rendered page exceeds the decoded-pixel limit");
      }

      if (!cache->reserve(reservation, bytes)) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Page RGB budget is held by cached or pinned pages");
      }

      expected = bytes;
    },
    stop);

  if (!admitted || !image || image->size.width <= 0 || image->size.height <= 0) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Page renderer returned pixels without valid admission");
  }

  const auto width = static_cast<std::size_t>(image->size.width);
  const auto height = static_cast<std::size_t>(image->size.height);

  if (width > std::numeric_limits<std::size_t>::max() / height / 3 || width * height * 3 != expected ||
      image->pixels.size() != expected) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Rendered page disagrees with its admitted RGB dimensions");
  }

  const auto actual = image->pixels.capacity();

  if (actual > expected && !cache->reserve(reservation, actual - expected)) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Page RGB allocation exceeds the available byte budget");
  }

  // Source decoder temporaries are gone before the final-owner charge is armed.
  // Thus all remaining pixel aliases share this one lifetime/accounting owner.
  auto owner = std::make_shared<ChargedImage>();

  owner->budget = cache->budget;
  owner->image = std::move(image);
  owner->bytes = reservation.transfer();

  auto result = std::shared_ptr<const RgbImage>(owner, owner->image.get());

  if (!stop.stop_requested()) {
    try {
      cache->put(index, result);
    } catch (const std::bad_alloc &) {
      // Cache insertion is optional; the already validated owning result remains usable.
    }
  }

  return result;
}

class PageJob final : public portals::BackgroundJob {
public:
  PageJob(std::shared_ptr<const PageSource> source, std::shared_ptr<PageCache> cache,
          portals::ModelRequest<LoadedPage> request, PageModelOptions options)
      : source_(std::move(source)), cache_(std::move(cache)), request_(std::move(request)), options_(options),
        fallback_(std::make_shared<PageSnapshot>(source_->pages().size(), request_.range().first,
                                                 std::string("Could not load comic page"))) {
  }

  void run(std::stop_token stop) noexcept override {
    if (stop.stop_requested() || request_.stopRequested()) {
      return;
    }

    try {
      auto image = loadPixels(*source_, static_cast<std::size_t>(request_.range().first), options_, cache_, stop);

      if (!stop.stop_requested() && !request_.stopRequested()) {
        result_ = std::make_shared<PageSnapshot>(source_->pages().size(), request_.range().first, std::move(image));
      }
    } catch (const std::exception &error) {
      try {
        result_ =
          std::make_shared<PageSnapshot>(source_->pages().size(), request_.range().first, std::string(error.what()));
      } catch (...) {
        result_ = fallback_;
      }
    } catch (...) {
      result_ = fallback_;
    }
  }

  std::expected<void, portals::AsyncError> publish() override {
    if (stopToken().stop_requested() || request_.stopRequested() || !result_) {
      return std::unexpected(portals::AsyncError::CANCELLED);
    }

    const auto completed = request_.complete(result_);

    if (completed) {
      return {};
    }

    switch (completed.error()) {
    case portals::SchedulerError::WOULD_BLOCK:
      return std::unexpected(portals::AsyncError::WOULD_BLOCK);
    case portals::SchedulerError::NO_MEMORY:
      return std::unexpected(portals::AsyncError::NO_MEMORY);
    case portals::SchedulerError::CLOSED:
      return std::unexpected(portals::AsyncError::CLOSED);
    default:
      return std::unexpected(portals::AsyncError::CALLBACK_FAILED);
    }
  }

private:
  std::shared_ptr<const PageSource> source_;
  std::shared_ptr<PageCache> cache_;
  portals::ModelRequest<LoadedPage> request_;
  PageModelOptions options_;
  std::shared_ptr<const PageSnapshot> fallback_;
  std::shared_ptr<const PageSnapshot> result_;
};
} // namespace

struct PageModel::State {
  State(portals::WidgetTree &tree, portals::Node<portals::Widget> context, portals::BackgroundExecutor &executor,
        std::shared_ptr<const PageSource> source, PageModelOptions options)
      : executor(executor), latest(executor), source(std::move(source)), options(options),
        cache(std::make_shared<PageCache>(options.cachePages, options.maxDecodedBytes)) {
    if (!this->source || this->source->pages().empty() || options.cachePages == 0 || options.maxDecodedBytes == 0 ||
        options.imageLimits.maxImageBytes == 0 || options.imageLimits.maxImagePixels == 0 ||
        this->source->pages().size() >= std::numeric_limits<std::uint64_t>::max()) {
      throw ReaderError(ErrorCode::IO_ERROR, "Invalid comic page model options/source");
    }

    auto created = portals::Model<LoadedPage>::create(
      tree, context, std::make_shared<PageSnapshot>(this->source->pages().size()), {1, 1, MAX_MODEL_WORK});

    if (!created) {
      modelFailure("Create comic page model", created.error());
    }

    model = std::move(*created);

    auto opened = model->openRange();

    if (!opened) {
      modelFailure("Open comic page range", opened.error());
    }

    consumer = std::move(*opened);
  }

  void close() noexcept {
    if (closed) {
      return;
    }

    closed = true;
    latest.cancel();

    if (active) {
      active->cancel();
    }

    active.reset();
    (void)consumer.close();
    consumer = {};
    model.reset();
    image.reset();
    cache->clear();
    error.clear();
    readiness = PageLoadState::PENDING;
  }

  void beginRequest() {
    if (!needsRequest) {
      return;
    }

    auto request = consumer.request({index, 1}, source);

    if (!request) {
      if (request.error() == portals::TreeError::WOULD_BLOCK) {
        return;
      }

      modelFailure("Request comic page range", request.error());
    }

    active = *request;

    try {
      auto job = std::make_unique<PageJob>(source, cache, *request, options);
      const auto admitted = latest.replace(std::move(job));

      if (!admitted) {
        throw ReaderError(ErrorCode::IO_ERROR, "Could not admit comic page worker (kind " +
                                                 std::to_string(static_cast<int>(admitted.error())) + ")");
      }

      needsRequest = false;
    } catch (...) {
      request->cancel();
      active.reset();
      latest.cancel();
      throw;
    }
  }

  portals::BackgroundExecutor &executor;
  portals::BackgroundLatest latest;
  std::shared_ptr<const PageSource> source;
  PageModelOptions options;
  std::shared_ptr<PageCache> cache;
  std::unique_ptr<portals::Model<LoadedPage>> model;
  portals::ModelConsumer<LoadedPage> consumer;
  std::optional<portals::ModelRequest<LoadedPage>> active;
  std::shared_ptr<const RgbImage> image;
  std::string error;
  std::size_t index{};
  PageLoadState readiness{PageLoadState::PENDING};
  bool closed{}, hasIntent{}, needsRequest{}, changed{};
};

PageModel::PageModel(portals::WidgetTree &tree, portals::Node<portals::Widget> context,
                     portals::BackgroundExecutor &executor, std::shared_ptr<const PageSource> source,
                     PageModelOptions options)
    : state_(std::make_unique<State>(tree, context, executor, std::move(source), options)) {
}

PageModel::~PageModel() {
  close();
}

void PageModel::request(std::size_t index) {
  auto &state = *state_;

  if (state.closed || index >= state.source->pages().size()) {
    throw ReaderError(ErrorCode::IO_ERROR, "Comic page index is out of bounds or the model is closed");
  }

  if (state.hasIntent && state.index == index && state.readiness != PageLoadState::FAILED) {
    return;
  }

  state.latest.cancel();

  if (state.active) {
    state.active->cancel();
  }

  state.active.reset();
  state.image.reset();
  state.error.clear();
  state.index = index;
  state.hasIntent = true;
  state.needsRequest = true;
  state.readiness = PageLoadState::PENDING;
  state.changed = true;
  state.beginRequest();
}

bool PageModel::service() {
  auto &state = *state_;

  if (state.closed) {
    return false;
  }

  state.executor.service();
  state.beginRequest();

  const auto admission = state.latest.service();

  if (!admission) {
    throw ReaderError(ErrorCode::IO_ERROR, "Comic worker admission failed");
  }

  const auto diagnostic = state.model->lastError();

  if (!diagnostic) {
    modelFailure("Read comic model diagnostic", diagnostic.error());
  }

  if (*diagnostic) {
    modelFailure("Apply comic model completion", **diagnostic);
  }

  if (state.hasIntent && !state.needsRequest) {
    const auto frame = state.model->pin();

    if (!frame) {
      modelFailure("Pin comic page model", frame.error());
    }

    const auto range = frame->range(state.consumer.id());

    if (!range) {
      modelFailure("Read comic page range", range.error());
    }

    if (range->state() == portals::RangeState::FAILED && state.readiness != PageLoadState::FAILED) {
      state.error = range->error();
      state.image.reset();
      state.readiness = PageLoadState::FAILED;
      state.changed = true;
    } else if (range->state() == portals::RangeState::READY && state.readiness != PageLoadState::READY) {
      const auto &row = range->rows().front().value;

      if (row.index != state.index || !row.image) {
        throw ReaderError(ErrorCode::IO_ERROR, "Comic model returned a foreign or empty page");
      }

      state.image = row.image;
      state.readiness = PageLoadState::READY;
      state.changed = true;
    }
  }

  return std::exchange(state.changed, false);
}

PageLoadState PageModel::state() const noexcept {
  return state_->readiness;
}

std::size_t PageModel::pageIndex() const noexcept {
  return state_->index;
}

std::string_view PageModel::error() const noexcept {
  return state_->error;
}

std::shared_ptr<const RgbImage> PageModel::image() const noexcept {
  return state_->image;
}

std::size_t PageModel::chargedBytes() const noexcept {
  return state_->cache->budget->charged.load();
}

void PageModel::close() noexcept {
  state_->close();
}
} // namespace reader
