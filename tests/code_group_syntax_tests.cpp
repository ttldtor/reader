// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../src/render/code_group_source.hpp"
#include "../src/render/code_group_syntax.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <future>
#include <iostream>
#include <mutex>
#include <portals/background.hpp>
#include <source_location>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace reader::detail {
/** @brief Private test access; no installed API or runtime configuration is exposed. */
struct CodeGroupSyntaxTestAccess {
  using Factory = CodeGroupSyntaxCache::SourceFactory;

  static std::expected<void, portals::SourceError> install(CodeGroupSyntaxCache &cache, Factory factory,
                                                           void *context) {
    return cache.setSourceFactory(factory, context);
  }
};
} // namespace reader::detail

namespace {
using namespace reader;
using namespace reader::detail;
using namespace portals;
using namespace std::chrono_literals;

void check(bool value, std::source_location where = std::source_location::current()) {
  if (!value)
    throw std::runtime_error("Code-group syntax check failed at line " + std::to_string(where.line()));
}

template <class Function> auto worker(Function operation) {
  return std::async(std::launch::async, std::move(operation)).get();
}

std::shared_ptr<SourceBudget> budget() {
  auto root = SourceBudget::create({.maxBytes = 16 * 1024 * 1024, .maxConsumers = 16});

  check(root.has_value());

  return *root;
}

std::shared_ptr<CodeGroupSyntaxCache> cache(const std::shared_ptr<SourceBudget> &root) {
  auto result = CodeGroupSyntaxCache::create(root);

  check(result.has_value());

  return std::move(*result);
}

Paragraph paragraph(std::size_t group, std::string text) {
  Paragraph result;

  result.preformatted = true;
  result.codeGroup = group;
  result.codeProfile = findCodeLanguage("d");
  result.spans.push_back({std::move(text)});

  check(result.codeProfile != nullptr);

  return result;
}

void previewResumeAndCanonicalFeff() {
  auto root = budget();
  auto syntax = cache(root);
  auto book = std::make_shared<Document>();
  const std::string fragment = "\xEF\xBB\xBF"
                               "/* module stays a comment */ immutable n = 42;";

  book->blocks.emplace_back(paragraph(1, "xx " + fragment));
  const auto initialConsumers = root->usage().consumers;
  const auto result = worker([syntax, book, &fragment] {
    std::array<CodeSyntaxRun, 128> all{};
    const auto full = syntax->project(book, 0, 3, fragment, all);

    check(full.has_value() && full->accuracy == DocumentSyntaxAccuracy::PREVIEW);
    check(full->projection.complete && full->projection.nextSourceOffset == 3 + fragment.size());
    check(full->projection.produced != 0 && all[0].sourceOffset == 3);

    std::vector<std::string_view> expected(fragment.size());

    for (std::size_t index = 0; index < full->projection.produced; ++index)
      for (std::uint64_t byte = all[index].sourceOffset; byte < all[index].sourceOffset + all[index].sourceLength;
           ++byte) {
        check(byte >= 3 && byte - 3 < expected.size());
        expected[static_cast<std::size_t>(byte - 3)] = all[index].role;
      }

    std::vector<std::string_view> resumed(fragment.size());
    std::uint64_t cursor = 3;
    std::size_t calls{};

    while (cursor < 3 + fragment.size()) {
      std::array<CodeSyntaxRun, 1> one{};
      const auto part = syntax->project(book, 0, 3, fragment, one, {}, cursor);

      check(part.has_value() && part->accuracy == DocumentSyntaxAccuracy::PREVIEW);
      check(part->projection.produced == 1 && part->projection.nextSourceOffset > cursor);
      check(++calls <= fragment.size());

      for (std::uint64_t byte = one[0].sourceOffset; byte < one[0].sourceOffset + one[0].sourceLength; ++byte) {
        check(byte >= 3 && byte - 3 < resumed.size());
        resumed[static_cast<std::size_t>(byte - 3)] = one[0].role;
      }

      cursor = part->projection.nextSourceOffset;
    }

    check(expected == resumed);
    check(!expected[0].empty() && !expected[1].empty() && !expected[2].empty());

    return calls;
  });

  check(result > 1 && syntax->status().refining);
  check(root->usage().consumers == initialConsumers);
  check(book.use_count() == 1);
}

class PreviewOnlyExecutor final : public BackgroundExecutor {
public:
  std::expected<BackgroundTicket, BackgroundError> submit(std::unique_ptr<BackgroundJob> &) override {
    ++submissions;
    return std::unexpected(BackgroundError::UNAVAILABLE);
  }

  void service() noexcept override {
  }

  std::uint64_t capacityEpoch() const noexcept override {
    return 0;
  }

  unsigned submissions{};
};

void boundedPendingAndUnsupportedHost() {
  auto root = budget();
  auto syntax = cache(root);
  auto book = std::make_shared<Document>();

  for (std::size_t group = 1; group <= 5; ++group)
    book->blocks.emplace_back(paragraph(group, "immutable a = 1;"));

  const auto consumers = root->usage().consumers;

  worker([syntax, book] {
    std::array<CodeSyntaxRun, 32> output{};

    for (std::size_t block = 0; block < 5; ++block) {
      const auto &text = std::get<Paragraph>(book->blocks[block]).spans[0].text;
      const auto result = syntax->project(book, block, 0, text, output);

      check(result.has_value() && result->accuracy == DocumentSyntaxAccuracy::PREVIEW);
    }
  });

  check(root->usage().consumers == consumers);
  check(syntax->status().failure && syntax->status().failure->source.code == SourceError::WOULD_BLOCK);
  PreviewOnlyExecutor executor;

  syntax->service(executor);

  check(!syntax->status().refining);
  check(syntax->status().failure && syntax->status().failure->source.code == SourceError::UNSUPPORTED);
  const auto epoch = syntax->epoch();

  for (unsigned repeat = 0; repeat < 20; ++repeat)
    syntax->service(executor);

  check(executor.submissions == 0 && syntax->epoch() == epoch);
  check(root->usage().consumers == consumers);
}

struct ProjectionReply {
  std::expected<CodeGroupSyntaxProjection, SourceError> result;
  std::array<CodeSyntaxRun, 256> runs{};
};

/** @brief Finite test host request; executes the real worker-storage borrowing path. */
class ProjectionJob final : public BackgroundJob {
public:
  ProjectionJob(std::shared_ptr<CodeGroupSyntaxCache> syntax, std::shared_ptr<const Document> book, std::size_t block,
                std::promise<ProjectionReply> promise)
      : syntax_(std::move(syntax)), book_(std::move(book)), block_(block), promise_(std::move(promise)) {
  }

  void run(std::stop_token stop) noexcept override {
    try {
      const auto &text = std::get<Paragraph>(book_->blocks[block_]).spans[0].text;

      reply_.result = syntax_->project(book_, block_, 0, text, reply_.runs, stop);
    } catch (...) {
      reply_.result = std::unexpected(SourceError::CALLBACK_FAILED);
    }
  }

  std::expected<void, AsyncError> publish() override {
    promise_.set_value(std::move(reply_));
    return {};
  }

private:
  std::shared_ptr<CodeGroupSyntaxCache> syntax_;
  std::shared_ptr<const Document> book_;
  std::size_t block_{};
  std::promise<ProjectionReply> promise_;
  ProjectionReply reply_;
};

struct SubmittedProjection {
  std::future<ProjectionReply> future;
  BackgroundTicket ticket;
};

SubmittedProjection submitProjection(BackgroundPool &pool, const std::shared_ptr<CodeGroupSyntaxCache> &syntax,
                                     const std::shared_ptr<const Document> &book, std::size_t block) {
  std::promise<ProjectionReply> promise;
  auto future = promise.get_future();
  std::unique_ptr<BackgroundJob> job = std::make_unique<ProjectionJob>(syntax, book, block, std::move(promise));
  auto admitted = pool.submit(job);

  check(admitted.has_value());

  return {std::move(future), std::move(*admitted)};
}

ProjectionReply projectOnPool(BackgroundPool &pool, const std::shared_ptr<CodeGroupSyntaxCache> &syntax,
                              const std::shared_ptr<const Document> &book, std::size_t block) {
  auto request = submitProjection(pool, syntax, book, block);

  check(request.future.wait_for(5s) == std::future_status::ready);

  return request.future.get();
}

struct SealGate {
  std::atomic<bool> armed{};
  std::promise<void> entered;
  std::mutex mutex;
  std::condition_variable_any changed;
  bool released{};

  void release() noexcept {
    {
      std::lock_guard lock(mutex);

      released = true;
    }

    changed.notify_all();
  }
};

/** @brief Always release the finite gate before a failing assertion unwinds the owning pool. */
struct ReleaseSealGate {
  std::shared_ptr<SealGate> gate;

  ~ReleaseSealGate() {
    gate->release();
  }
};

class GatedGroupSession final : public ByteDocumentReadSession {
public:
  GatedGroupSession(std::shared_ptr<const Document> book, std::shared_ptr<SealGate> gate, std::uint64_t extent)
      : book_(std::move(book)), gate_(std::move(gate)), extent_(extent) {
  }

  ByteDocumentMetadata metadata() const noexcept override {
    return {1, extent_};
  }

  std::expected<ByteReadResult, DocumentError> read(const ByteReadCommand &command, std::span<std::byte> destination,
                                                    std::stop_token stop) override {
    if (stop.stop_requested())
      return std::unexpected(DocumentError{SourceError::CANCELLED});

    if (!book_ || command.dataRevision != 1 || command.offset > extent_)
      return std::unexpected(DocumentError{SourceError::INVALID_ARGUMENT});

    const auto &text = std::get<Paragraph>(book_->blocks[0]).spans[0].text;
    const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(destination.size(), extent_ - command.offset));

    if (amount)
      std::memcpy(destination.data(), text.data() + static_cast<std::size_t>(command.offset), amount);

    return ByteReadResult{amount, command.offset + amount == extent_};
  }

  std::expected<void, DocumentError> seal(std::stop_token stop) override {
    if (gate_->armed.exchange(false)) {
      gate_->entered.set_value();
      std::unique_lock lock(gate_->mutex);

      if (!gate_->changed.wait(lock, stop, [&] {
            return gate_->released;
          }))
        return std::unexpected(DocumentError{SourceError::CANCELLED});
    }

    if (stop.stop_requested())
      return std::unexpected(DocumentError{SourceError::CANCELLED});

    book_.reset();

    return {};
  }

private:
  std::shared_ptr<const Document> book_;
  std::shared_ptr<SealGate> gate_;
  std::uint64_t extent_{};
};

/** @brief Finite immutable fixture whose independent seal can hold the real artifact projection mutex. */
class GatedGroupProvider final : public ByteDocumentProvider {
public:
  GatedGroupProvider(std::weak_ptr<const Document> book, std::shared_ptr<SealGate> gate, std::uint64_t extent)
      : book_(std::move(book)), gate_(std::move(gate)), extent_(extent) {
  }

  ByteDocumentCapabilities capabilities() const noexcept override {
    return {.seekable = true, .immutable = true, .readSessions = true, .independentReadSessions = true};
  }

  std::expected<ByteDocumentMetadata, DocumentError> metadata(std::stop_token stop) override {
    if (stop.stop_requested())
      return std::unexpected(DocumentError{SourceError::CANCELLED});

    if (book_.expired())
      return std::unexpected(DocumentError{SourceError::CLOSED});

    return ByteDocumentMetadata{1, extent_};
  }

  std::expected<ByteReadResult, DocumentError> read(const ByteReadCommand &, std::span<std::byte>,
                                                    std::stop_token) override {
    return std::unexpected(DocumentError{SourceError::UNSUPPORTED});
  }

  std::expected<std::unique_ptr<ByteDocumentReadSession>, DocumentError>
  openReadSession(std::stop_token stop) override {
    if (stop.stop_requested())
      return std::unexpected(DocumentError{SourceError::CANCELLED});

    auto book = book_.lock();

    if (!book)
      return std::unexpected(DocumentError{SourceError::CLOSED});

    return std::unique_ptr<ByteDocumentReadSession>(new GatedGroupSession(std::move(book), gate_, extent_));
  }

private:
  std::weak_ptr<const Document> book_;
  std::shared_ptr<SealGate> gate_;
  std::uint64_t extent_{};
};

struct GatedFactoryContext {
  std::weak_ptr<const Document> book;
  std::shared_ptr<SealGate> gate;
};

std::expected<std::shared_ptr<ByteDocumentSource>, DocumentError>
gatedSourceFactory(const CodeGroupDescriptor &descriptor, std::shared_ptr<SourceBudget> root, void *raw) {
  auto &context = *static_cast<GatedFactoryContext *>(raw);

  return ByteDocumentSource::create(
    std::make_shared<GatedGroupProvider>(context.book, context.gate, descriptor.extent()), std::move(root));
}

void stationaryBusyProjectionWakesExactlyOnce() {
  auto root = budget();
  const auto baseline = root->usage().bytes;
  auto book = std::make_shared<Document>();

  book->blocks.emplace_back(paragraph(1, "module sample; immutable n = 42;"));
  auto gate = std::make_shared<SealGate>();
  GatedFactoryContext context{book, gate};
  auto syntax = cache(root);

  check(CodeGroupSyntaxTestAccess::install(*syntax, gatedSourceFactory, &context).has_value());
  auto admitted = BackgroundPool::create({.workers = 2, .pending = 8});

  check(admitted.has_value());
  auto pool = std::move(*admitted);
  ReleaseSealGate releaseOnFailure{gate};
  auto entered = gate->entered.get_future();
  const auto firstPreview = projectOnPool(*pool, syntax, book, 0);

  check(firstPreview.result.has_value() && firstPreview.result->accuracy == DocumentSyntaxAccuracy::PREVIEW);
  ProjectionReply ready;
  const auto deadline = std::chrono::steady_clock::now() + 10s;

  do {
    syntax->service(*pool);
    ready = projectOnPool(*pool, syntax, book, 0);

    check(ready.result.has_value());

    if (ready.result->accuracy == DocumentSyntaxAccuracy::EXACT)
      break;

    std::this_thread::sleep_for(2ms);
  } while (std::chrono::steady_clock::now() < deadline);

  check(ready.result.has_value() && ready.result->accuracy == DocumentSyntaxAccuracy::EXACT);
  check(!CodeGroupSyntaxTestAccess::install(*syntax, gatedSourceFactory, &context));
  gate->armed = true;
  auto held = submitProjection(*pool, syntax, book, 0);

  check(entered.wait_for(5s) == std::future_status::ready);
  const auto busy = projectOnPool(*pool, syntax, book, 0);

  check(busy.result.has_value() && busy.result->accuracy == DocumentSyntaxAccuracy::PREVIEW);
  const auto blockedEpoch = syntax->epoch();

  for (unsigned repeat = 0; repeat < 10; ++repeat) {
    syntax->service(*pool);
    check(syntax->epoch() == blockedEpoch);
  }

  gate->release();
  check(held.future.wait_for(5s) == std::future_status::ready);
  const auto released = held.future.get();

  check(released.result.has_value() && released.result->accuracy == DocumentSyntaxAccuracy::EXACT);
  check(syntax->epoch() == blockedEpoch);
  syntax->service(*pool);
  check(syntax->epoch() == blockedEpoch + 1);

  for (unsigned repeat = 0; repeat < 10; ++repeat)
    syntax->service(*pool);

  check(syntax->epoch() == blockedEpoch + 1);
  const auto refined = projectOnPool(*pool, syntax, book, 0);

  check(refined.result.has_value() && refined.result->accuracy == DocumentSyntaxAccuracy::EXACT);
  check(!syntax->status().failure);
  syntax->cancel();
  syntax.reset();
  book.reset();
  pool.reset();
  check(root->usage().bytes == baseline);
}

void exactCrossParagraphContextAndRetirement() {
  auto root = budget();
  const auto baseline = root->usage().bytes;
  auto syntax = cache(root);
  auto book = std::make_shared<Document>();

  book->blocks.emplace_back(paragraph(7, "/* context opened in previous paragraph"));
  book->blocks.emplace_back(paragraph(7, "module stays_comment */ immutable n = 42;"));
  auto admitted = BackgroundPool::create({.workers = 2, .pending = 8});

  check(admitted.has_value());
  auto pool = std::move(*admitted);
  const auto first = projectOnPool(*pool, syntax, book, 1);

  check(first.result.has_value() && first.result->accuracy == DocumentSyntaxAccuracy::PREVIEW);
  check(first.result->projection.produced && first.runs[0].sourceOffset == 0);
  check(first.runs[0].role == "syntax.keyword");
  const auto pendingEpoch = syntax->epoch();
  ProjectionReply exact;
  const auto deadline = std::chrono::steady_clock::now() + 10s;

  do {
    syntax->service(*pool);
    exact = projectOnPool(*pool, syntax, book, 1);

    check(exact.result.has_value());

    if (exact.result->accuracy == DocumentSyntaxAccuracy::EXACT)
      break;

    std::this_thread::sleep_for(2ms);
  } while (std::chrono::steady_clock::now() < deadline);

  check(exact.result.has_value() && exact.result->accuracy == DocumentSyntaxAccuracy::EXACT);
  check(exact.result->projection.complete && exact.runs[0].sourceOffset == 0);
  check(exact.runs[0].role == "syntax.comment");
  check(syntax->epoch() > pendingEpoch && !syntax->status().refining);
  check(!syntax->status().failure);
  const auto qualifiedEpoch = syntax->epoch();

  for (const auto block : {std::size_t{0}, std::size_t{1}, std::size_t{0}}) {
    const auto another = projectOnPool(*pool, syntax, book, block);

    check(another.result.has_value() && another.result->accuracy == DocumentSyntaxAccuracy::EXACT);
    syntax->service(*pool);
  }

  check(syntax->epoch() == qualifiedEpoch);
  check(pool->workerStorage()->stats().slots == 1);

  // Projection cancellation is independent of the completed source artifact.
  std::stop_source stop;

  stop.request_stop();
  worker([syntax, book, token = stop.get_token()] {
    std::array<CodeSyntaxRun, 8> runs{};
    const auto &text = std::get<Paragraph>(book->blocks[1]).spans[0].text;
    const auto result = syntax->project(book, 1, 0, text, runs, token);

    check(!result && result.error() == SourceError::CANCELLED);
  });

  const auto reused = projectOnPool(*pool, syntax, book, 1);

  check(reused.result.has_value() && reused.result->accuracy == DocumentSyntaxAccuracy::EXACT);
  syntax->cancel();
  syntax.reset();
  book.reset();
  pool.reset();
  check(root->usage().bytes == baseline);
}

void failedFullBuildKeepsPreviewAndDoesNotSpin() {
  auto root = budget();
  const auto baseline = root->usage().bytes;
  auto created = CodeGroupSyntaxCache::create(root, {.scratchBytes = 1});

  check(created.has_value());

  auto syntax = std::move(*created);
  auto book = std::make_shared<Document>();

  book->blocks.emplace_back(paragraph(1, "immutable n = 42;"));
  auto admitted = BackgroundPool::create({.workers = 2, .pending = 8});

  check(admitted.has_value());

  auto pool = std::move(*admitted);
  const auto initial = projectOnPool(*pool, syntax, book, 0);

  check(initial.result.has_value() && initial.result->accuracy == DocumentSyntaxAccuracy::PREVIEW);

  const auto deadline = std::chrono::steady_clock::now() + 10s;

  do {
    syntax->service(*pool);

    if (!syntax->status().refining && syntax->status().failure)
      break;

    std::this_thread::sleep_for(2ms);
  } while (std::chrono::steady_clock::now() < deadline);

  check(!syntax->status().refining && syntax->status().failure);
  check(syntax->status().failure->source.code == SourceError::PAGE_TOO_LARGE);
  const auto failedEpoch = syntax->epoch();

  for (unsigned repeat = 0; repeat < 5; ++repeat) {
    syntax->service(*pool);

    const auto preview = projectOnPool(*pool, syntax, book, 0);

    check(preview.result.has_value() && preview.result->accuracy == DocumentSyntaxAccuracy::PREVIEW);
  }

  check(syntax->epoch() == failedEpoch);
  syntax->cancel();
  syntax.reset();
  book.reset();
  pool.reset();
  check(root->usage().bytes == baseline);
}

void boundsForeignBytesAndClose() {
  auto root = budget();
  const auto baseline = root->usage().bytes;
  auto syntax = cache(root);
  auto book = std::make_shared<Document>();

  book->blocks.emplace_back(paragraph(1, "immutable n = 42;"));
  std::array<CodeSyntaxRun, 8> runs{};
  const auto ui = syntax->project(book, 0, 0, "immutable", runs);

  check(!ui && ui.error() == SourceError::WRONG_THREAD);
  worker([syntax, book] {
    std::array<CodeSyntaxRun, 8> output{};
    const auto foreign = syntax->project(book, 0, 0, "different", output);
    const auto invalidCursor = syntax->project(book, 0, 0, "immutable", output, {}, 20);
    const auto noOutput = syntax->project(book, 0, 0, "immutable", {});

    check(!foreign && foreign.error() == SourceError::INVALID_REPLY);
    check(!invalidCursor && invalidCursor.error() == SourceError::INVALID_ARGUMENT);
    check(!noOutput && noOutput.error() == SourceError::INVALID_ARGUMENT);
    const auto empty = syntax->project(book, 0, 0, "", output);

    check(empty.has_value() && empty->projection.complete && empty->accuracy == DocumentSyntaxAccuracy::NONE);
  });

  syntax->cancel();

  worker([syntax, book] {
    std::array<CodeSyntaxRun, 8> output{};
    const auto closed = syntax->project(book, 0, 0, "immutable", output);

    check(!closed && closed.error() == SourceError::CLOSED);
  });

  syntax.reset();
  check(root->usage().bytes == baseline);
}
} // namespace

int main() try {
  previewResumeAndCanonicalFeff();
  boundedPendingAndUnsupportedHost();
  stationaryBusyProjectionWakesExactlyOnce();
  exactCrossParagraphContextAndRetirement();
  failedFullBuildKeepsPreviewAndDoesNotSpin();
  boundsForeignBytesAndClose();
  std::cout << "Code-group syntax: 6 cases passed\n";

  return 0;
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';

  return 1;
}
