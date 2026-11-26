// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/page_model.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <portals/background.hpp>
#include <portals/scheduler.hpp>
#include <stdexcept>
#include <thread>

namespace {
using namespace reader;
using namespace portals;
using namespace std::chrono_literals;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

template <class T, class E> T take(std::expected<T, E> result) {
  check(result.has_value(), "Test fixture unexpectedly rejected an operation");

  if constexpr (!std::is_void_v<T>)
    return std::move(*result);
}

// Original 2x2 RGB PNG, also used by Reader's original book fixtures.
constexpr std::array<std::uint8_t, 77> PNG{137, 80,  78, 71,  13,  10,  26,  10, 0,  0,   0,   13, 73,  72,  68,  82,
                                           0,   0,   0,  2,   0,   0,   0,   2,  8,  2,   0,   0,  0,   253, 212, 154,
                                           115, 0,   0,  0,   20,  73,  68,  65, 84, 120, 156, 99, 248, 207, 192, 192,
                                           0,   194, 12, 255, 255, 255, 255, 15, 0,  31,  238, 5,  251, 176, 184, 151,
                                           201, 0,   0,  0,   0,   73,  69,  78, 68, 174, 66,  96, 130};
constexpr std::size_t RGB_BYTES = 2 * 2 * 3;

class FakeSource final : public ComicSource {
public:
  explicit FakeSource(std::size_t count = 5) : uiThread_(std::this_thread::get_id()) {
    for (std::size_t index = 0; index < count; ++index)
      pages_.push_back({std::to_string(index) + ".png", PNG.size()});
  }

  const std::filesystem::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  ComicKind kind() const noexcept override {
    return ComicKind::DIRECTORY;
  }

  std::span<const ComicPageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return 1;
  }

  std::vector<std::uint8_t> readPage(std::size_t index, std::stop_token stop) const override {
    ++reads;

    if (std::this_thread::get_id() == uiThread_)
      uiRead = true;

    if (gate.load() && index == 0) {
      entered = true;
      std::unique_lock lock(mutex_);
      condition_.wait(lock, stop, [&] {
        return !gate.load();
      });
    }

    if (stop.stop_requested()) {
      cancelled = true;
      throw ReaderError(ErrorCode::IO_ERROR, "Fixture read cancelled");
    }

    if (index == ioFailure.load())
      throw ReaderError(ErrorCode::IO_ERROR, "Fixture page I/O failed");

    if (index == badImage.load())
      return {1, 2, 3};

    return {PNG.begin(), PNG.end()};
  }

  mutable std::atomic<std::size_t> reads{};
  mutable std::atomic<bool> uiRead{}, entered{}, cancelled{};
  std::atomic<bool> gate{};
  std::atomic<std::size_t> ioFailure{SIZE_MAX}, badImage{SIZE_MAX};

private:
  const std::filesystem::path path_{"owned-fixture"};
  const std::string title_{"Original page model fixture"};
  const std::thread::id uiThread_;
  std::vector<ComicPageInfo> pages_;
  mutable std::mutex mutex_;
  mutable std::condition_variable_any condition_;
};

// A native page provider allocates RGB directly, with no encoded image payload.
class FakeRasterSource final : public PageSource {
public:
  enum class Contract {
    VALID,
    NO_ADMISSION,
    DOUBLE_ADMISSION,
    WRONG_SIZE
  };

  FakeRasterSource() : uiThread_(std::this_thread::get_id()) {
    for (std::size_t index = 0; index < 3; ++index) {
      pages_.push_back({"native-" + std::to_string(index), 0});
    }
  }

  const std::filesystem::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  BookFormat format() const noexcept override {
    return BookFormat::IMAGE_FOLDER;
  }

  std::span<const PageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return 7;
  }

  std::shared_ptr<const RgbImage> renderPage(std::size_t index, const Limits &, const PagePixelAdmission &admit,
                                             std::stop_token stop) const override {
    ++renders;

    if (std::this_thread::get_id() == uiThread_) {
      uiRender = true;
    }

    if (gate && index == 0) {
      entered = true;

      std::unique_lock lock(mutex_);

      condition_.wait(lock, stop, [&] {
        return !gate.load();
      });
    }

    if (stop.stop_requested()) {
      cancelled = true;

      throw ReaderError(ErrorCode::IO_ERROR, "Native page render cancelled");
    }

    const auto contract = behavior.load();

    if (contract != Contract::NO_ADMISSION) {
      admit(RGB_BYTES);

      if (contract == Contract::DOUBLE_ADMISSION) {
        admit(RGB_BYTES);
      }
    }

    // The allocation count proves rejected admission never reaches pixel storage.
    ++allocations;

    auto image = std::make_shared<RgbImage>();

    image->size = {2, 2};
    image->pixels.resize(contract == Contract::WRONG_SIZE ? RGB_BYTES - 1 : RGB_BYTES,
                         static_cast<std::uint8_t>(index));

    return image;
  }

  mutable std::atomic<std::size_t> renders{}, allocations{};
  mutable std::atomic<bool> uiRender{}, entered{}, cancelled{};
  std::atomic<bool> gate{};
  std::atomic<Contract> behavior{Contract::VALID};

private:
  const std::filesystem::path path_{"owned-native-fixture"};
  const std::string title_{"Original native raster pages"};
  const std::thread::id uiThread_;
  std::vector<PageInfo> pages_;
  mutable std::mutex mutex_;
  mutable std::condition_variable_any condition_;
};

struct Fixture {
  explicit Fixture(SchedulerOptions options = {})
      : scheduler(take(Scheduler::create(options))), tree(take(WidgetTree::create(*scheduler))),
        root(take(tree->root())), pool(take(BackgroundPool::create({1, 1}))) {
  }

  void step(PageModel &model) {
    take(scheduler->dispatch());
    (void)model.service();
  }

  std::unique_ptr<Scheduler> scheduler;
  std::unique_ptr<WidgetTree> tree;
  Node<Widget> root;
  std::unique_ptr<BackgroundPool> pool;
};

template <class Predicate, class Pump> void waitFor(Predicate predicate, Pump pump, const char *message) {
  const auto deadline = std::chrono::steady_clock::now() + 5s;

  while (!predicate() && std::chrono::steady_clock::now() < deadline) {
    pump();
    std::this_thread::sleep_for(1ms);
  }

  check(predicate(), message);
}

void readyAndCache() {
  Fixture fixture;

  auto source = std::make_shared<FakeSource>();

  PageModel model(*fixture.tree, fixture.root, *fixture.pool, source);
  check(source->reads == 0, "Creating a page model must not load pages");
  model.request(0);
  check(model.state() == PageLoadState::PENDING && !model.image(), "A new range must start pending");
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "Requested page did not become ready");

  auto first = model.image();

  check(first && first->size == PixelSize{2, 2} && first->pixels.size() == RGB_BYTES,
        "Ready page must retain original decoded RGB pixels");
  check(!source->uiRead && source->reads == 1, "Page loading must run off the UI thread");

  for (int count = 0; count < 30; ++count) {
    (void)model.image();
    (void)model.service();
  }

  check(source->reads == 1, "Ready view reads must not initiate more source I/O");
  model.request(1);
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "Second page did not become ready");
  check(model.pageIndex() == 1 && model.chargedBytes() == RGB_BYTES * 2, "Ready pages must be charged");
  model.request(0);
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "Cached page did not become ready");
  check(model.image() == first && source->reads == 2, "Cached immutable source pixels should be reused");
  model.close();
  check(first->pixels.size() == RGB_BYTES && model.chargedBytes() == RGB_BYTES,
        "Model close must preserve and charge externally pinned pixels");
  first.reset();
  waitFor(
    [&] {
      return model.chargedBytes() == 0;
    },
    [&] {
      fixture.step(model);
    },
    "Final pixel owner must release its byte charge");
}

void errorsAndBoundaries() {
  Fixture fixture;

  auto source = std::make_shared<FakeSource>();

  source->ioFailure = 1;
  source->badImage = 2;
  PageModel model(*fixture.tree, fixture.root, *fixture.pool, source);
  bool rejected{};

  try {
    model.request(source->pages().size());
  } catch (const ReaderError &) {
    rejected = true;
  }

  check(rejected && source->reads == 0, "Invalid index must be rejected before work");
  model.request(1);
  waitFor(
    [&] {
      return model.state() == PageLoadState::FAILED;
    },
    [&] {
      fixture.step(model);
    },
    "Source failure was not published");
  check(model.error().find("Fixture page I/O failed") != std::string_view::npos && !model.image(),
        "Source diagnostic must be owned by failed presentation");
  model.request(2);
  waitFor(
    [&] {
      return model.state() == PageLoadState::FAILED;
    },
    [&] {
      fixture.step(model);
    },
    "Invalid page decode did not fail");
  check(!model.error().empty() && model.chargedBytes() == 0, "Invalid page must not retain RGB charges");
  model.request(0);
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "A later valid page must recover from domain failure");
  model.close();
  rejected = false;

  try {
    model.request(0);
  } catch (const ReaderError &) {
    rejected = true;
  }

  check(rejected, "A closed page model must reject new intent");
}

void pinnedBudget() {
  Fixture fixture;

  auto source = std::make_shared<FakeSource>();

  PageModel model(*fixture.tree, fixture.root, *fixture.pool, source, {.maxDecodedBytes = RGB_BYTES});
  model.request(0);
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "Budget first page");

  auto pinned = model.image();

  model.request(1);
  waitFor(
    [&] {
      return model.state() == PageLoadState::FAILED;
    },
    [&] {
      fixture.step(model);
    },
    "Pinned image should prevent overcommitting one-page byte budget");
  check(model.chargedBytes() == RGB_BYTES && pinned->pixels.size() == RGB_BYTES,
        "Eviction must not uncharge still-pinned pixels");
  pinned.reset();
  model.request(1);
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "Releasing the final pin should permit an explicit retry");
  check(model.chargedBytes() == RGB_BYTES, "Recovered page must respect the same byte bound");
}

void latestIntentAndClose() {
  Fixture fixture;

  auto source = std::make_shared<FakeSource>();

  source->gate = true;
  PageModel model(*fixture.tree, fixture.root, *fixture.pool, source);
  model.request(0);
  waitFor(
    [&] {
      return source->entered.load();
    },
    [] {
    },
    "Controlled worker did not enter source read");

  for (std::size_t index = 1; index < 100; ++index)
    model.request(1 + index % 4);

  model.request(4);
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "Latest range must eventually supersede cancelled work");
  check(model.pageIndex() == 4 && source->cancelled, "Stale range must not overwrite latest page");
  model.close();
  fixture.pool->requestStop();
  fixture.pool->join();
}

void encodedLimitAndRunningClose() {
  Fixture fixture;

  auto source = std::make_shared<FakeSource>();

  Limits limits;
  limits.maxImageBytes = PNG.size() - 1;

  {
    PageModel model(*fixture.tree, fixture.root, *fixture.pool, source, {.imageLimits = limits});
    model.request(0);
    waitFor(
      [&] {
        return model.state() == PageLoadState::FAILED;
      },
      [&] {
        fixture.step(model);
      },
      "Oversized encoded descriptor must fail before reading its payload");
    check(source->reads == 0, "Encoded-byte rejection must not perform source I/O");
  }

  source->gate = true;
  PageModel loading(*fixture.tree, fixture.root, *fixture.pool, source);
  loading.request(0);
  waitFor(
    [&] {
      return source->entered.load();
    },
    [] {
    },
    "Close fixture did not enter worker I/O");
  loading.close();
  fixture.pool->requestStop();
  fixture.pool->join();
  check(source->cancelled && !loading.image(), "Closing a book must cancel its controlled source read");
}

void nativeRasterAdmissionAndPins() {
  Fixture fixture;

  auto source = std::make_shared<FakeRasterSource>();

  PageModel model(*fixture.tree, fixture.root, *fixture.pool, source, {.maxDecodedBytes = RGB_BYTES});
  check(source->renders == 0, "Native source construction performed rendering");
  model.request(0);
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "Native raster page did not become ready");

  auto first = model.image();

  check(first && first->size == PixelSize{2, 2} && first->pixels.size() == RGB_BYTES && source->renders == 1 &&
          source->allocations == 1 && !source->uiRender,
        "Direct pixels must be owning, admitted and produced on a worker");
  check(source->outline().empty(), "Generic raster source unexpectedly has an authored outline");

  for (int repeat = 0; repeat < 10; ++repeat) {
    model.request(0);
    (void)model.service();
    (void)model.image();
  }

  check(source->renders == 1, "Ready native-page reads or repeated intent rerendered pixels");
  model.request(1);
  waitFor(
    [&] {
      return model.state() == PageLoadState::FAILED;
    },
    [&] {
      fixture.step(model);
    },
    "Pinned native pixels did not reject over-budget rendering");
  check(source->allocations == 1 && model.chargedBytes() == RGB_BYTES,
        "Rejected native admission allocated pixels or released an external pin's charge");
  first.reset();
  model.request(1);
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "Native page retry did not recover after final pin release");

  auto last = model.image();

  check(last && last->pixels.front() == 1 && source->allocations == 2,
        "Native page identity or admitted allocation count changed");
  model.close();
  check(last->pixels.size() == RGB_BYTES && model.chargedBytes() == RGB_BYTES,
        "Closing generic page model invalidated or uncharged native pixels");
  last.reset();
  waitFor(
    [&] {
      return model.chargedBytes() == 0;
    },
    [&] {
      fixture.step(model);
    },
    "Native final-owner release lost its byte charge");
}

void nativeRendererContractFailures() {
  for (const auto behavior : {FakeRasterSource::Contract::NO_ADMISSION, FakeRasterSource::Contract::DOUBLE_ADMISSION,
                              FakeRasterSource::Contract::WRONG_SIZE}) {
    Fixture fixture;

    auto source = std::make_shared<FakeRasterSource>();

    source->behavior = behavior;
    PageModel model(*fixture.tree, fixture.root, *fixture.pool, source);

    model.request(0);
    waitFor(
      [&] {
        return model.state() == PageLoadState::FAILED;
      },
      [&] {
        fixture.step(model);
      },
      "Native renderer admission/size violation did not fail");
    check(!model.image() && model.chargedBytes() == 0,
          "Failed native renderer retained published pixels or a byte reservation");

    if (behavior == FakeRasterSource::Contract::DOUBLE_ADMISSION) {
      check(source->allocations == 0, "A repeated admission reached native pixel allocation");
    }
  }
}

void nativeLatestIntentAndClose() {
  Fixture fixture;

  auto source = std::make_shared<FakeRasterSource>();

  source->gate = true;
  PageModel model(*fixture.tree, fixture.root, *fixture.pool, source);

  model.request(0);
  waitFor(
    [&] {
      return source->entered.load();
    },
    [] {
    },
    "Native source did not enter its controlled render");
  model.request(2);
  waitFor(
    [&] {
      return model.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(model);
    },
    "Latest native page did not replace cancelled work");
  check(source->cancelled && model.pageIndex() == 2 && model.image()->pixels.front() == 2,
        "Cancelled native rendering overwrote the latest page intent");
  model.close();
  fixture.pool->requestStop();
  fixture.pool->join();
}

void blockedPublicationClose() {
  SchedulerOptions options;
  options.data_capacity = 1;
  Fixture fixture(options);

  auto source = std::make_shared<FakeSource>();

  PageModel first(*fixture.tree, fixture.root, *fixture.pool, source);
  PageModel second(*fixture.tree, fixture.root, *fixture.pool, source);
  first.request(0);
  waitFor(
    [&] {
      return fixture.scheduler->metrics().data.pending == 1;
    },
    [&] {
      fixture.pool->service();
    },
    "First worker result did not occupy the bounded mailbox");
  second.request(1);
  waitFor(
    [&] {
      return fixture.scheduler->metrics().data.rejected > 0;
    },
    [&] {
      fixture.pool->service();
    },
    "Second publication did not encounter real mailbox backpressure");
  waitFor(
    [&] {
      return first.state() == PageLoadState::READY && second.state() == PageLoadState::READY;
    },
    [&] {
      fixture.step(first);
      (void)second.service();
    },
    "Freeing mailbox capacity must eventually publish the same prepared page");
  check(first.pageIndex() == 0 && second.pageIndex() == 1,
        "Publication retry must preserve independent latest page identities");

  first.request(2);
  waitFor(
    [&] {
      return fixture.scheduler->metrics().data.pending == 1;
    },
    [&] {
      fixture.pool->service();
    },
    "Close test did not refill the bounded mailbox");

  const auto rejected = fixture.scheduler->metrics().data.rejected;

  second.request(3);
  waitFor(
    [&] {
      return fixture.scheduler->metrics().data.rejected > rejected;
    },
    [&] {
      fixture.pool->service();
    },
    "Close test did not block a new publication");

  const auto started = std::chrono::steady_clock::now();

  first.close();
  second.close();
  fixture.pool->requestStop();
  fixture.pool->join();
  check(std::chrono::steady_clock::now() - started < 2s,
        "Closing blocked publications must not depend on later UI dispatch");
}
} // namespace

int main() {
  try {
    readyAndCache();
    errorsAndBoundaries();
    pinnedBudget();
    latestIntentAndClose();
    encodedLimitAndRunningClose();
    blockedPublicationClose();
    nativeRasterAdmissionAndPins();
    nativeRendererContractFailures();
    nativeLatestIntentAndClose();
    std::cout << "Lazy page model, ownership, cache, errors, cancellation and shutdown passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Page model failure: " << error.what() << '\n';

    return 1;
  }
}
