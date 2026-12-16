// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../src/render/code_group_source.hpp"

#include <algorithm>
#include <atomic>
#include <future>
#include <iostream>
#include <latch>
#include <limits>
#include <portals/code_language.hpp>
#include <source_location>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>

namespace {
using namespace reader;
using namespace reader::detail;
using namespace portals;
using namespace std::string_literals;

void check(bool value, std::source_location where = std::source_location::current()) {
  if (!value)
    throw std::runtime_error("Code-group source check failed at line " + std::to_string(where.line()));
}

template <class Function> auto worker(Function operation) {
  return std::async(std::launch::async, std::move(operation)).get();
}

std::shared_ptr<SourceBudget> budget(std::size_t bytes = 2 * 1024 * 1024) {
  auto root = SourceBudget::create({.maxBytes = bytes});

  check(root.has_value());

  return *root;
}

Paragraph paragraph(std::size_t group, std::initializer_list<std::string> pieces) {
  Paragraph result;

  result.preformatted = true;
  result.codeGroup = group;

  for (const auto &piece : pieces)
    result.spans.push_back({piece});

  return result;
}

CodeGroupDescriptor describe(const std::shared_ptr<const Document> &book, std::size_t seed = 0) {
  auto descriptor = worker([book, seed] {
    return describeCodeGroup(book, seed);
  });

  check(descriptor.has_value());

  return *descriptor;
}

std::string bytes(const DocumentBytePage &page) {
  const auto content = page.bytes();

  if (content.empty())
    return {};

  return std::string(reinterpret_cast<const char *>(content.data()), content.size());
}

void descriptorCoordinatesAndBoundaries() {
  auto book = std::make_shared<Document>();

  book->blocks.emplace_back(paragraph(9, {"outside"}));
  book->blocks.emplace_back(paragraph(3, {"ab", "", "cd"}));
  book->blocks.emplace_back(paragraph(3, {}));
  book->blocks.emplace_back(paragraph(3, {"x\ny"}));
  book->blocks.emplace_back(ImageBlock{});
  book->blocks.emplace_back(paragraph(3, {"separate"}));
  const auto *profile = findCodeLanguage("d");

  check(profile != nullptr);

  for (std::size_t block = 1; block < 4; ++block)
    std::get<Paragraph>(book->blocks[block]).codeProfile = profile;

  const auto descriptor = describe(book, 2);

  check(descriptor.firstBlock() == 1 && descriptor.endBlock() == 4);
  check(descriptor.group() == 3 && descriptor.extent() == 9);
  check(descriptor.profile() == profile);
  check(book.use_count() == 1);
  check(describe(book, 1).profile() == findCodeLanguage("d"));
  auto other = std::make_shared<Document>(*book);

  worker([book, other, descriptor] {
    check(descriptor.offset(*book, 1, 0) == 0);
    check(descriptor.offset(*book, 1, 4) == 4);
    check(descriptor.offset(*book, 2, 0) == 5);
    check(descriptor.offset(*book, 3, 0) == 6);
    check(descriptor.offset(*book, 3, 3) == 9);
    check(!descriptor.offset(*book, 1, 5));
    check(!descriptor.offset(*book, 4, 0));
    const auto foreign = descriptor.offset(*other, 1, 0);

    check(!foreign && foreign.error() == SourceError::STALE_SOURCE);
  });

  const auto isolated = describe(book, 5);

  check(isolated.firstBlock() == 5 && isolated.endBlock() == 6 && isolated.extent() == 8);
  static_assert(std::is_same_v<decltype(descriptor.extent()), std::uint64_t>);
  static_assert(!std::is_default_constructible_v<CodeGroupDescriptor>);
}

void exactRawSeamsAndRandomReads() {
  auto book = std::make_shared<Document>();

  book->blocks.emplace_back(paragraph(1, {"\xEF", "\xBB\xBF", "a\xCC", "\x81", "\r\n", "\0x"s}));
  book->blocks.emplace_back(paragraph(1, {}));
  book->blocks.emplace_back(paragraph(1, {"tail\n"}));
  const auto descriptor = describe(book);
  auto root = budget();
  const auto baseline = root->usage().bytes;

  {
    auto group = CodeGroupSource::create(descriptor, root, {.maxPageBytes = 3});

    check(group.has_value());
    check(book.use_count() == 1);
    check(group->source()->capabilities().readSessions);
    check(group->source()->capabilities().independentReadSessions);
    const auto wrongThread = group->source()->inspect();

    check(!wrongThread && wrongThread.error().code == SourceError::WRONG_THREAD);
    worker([source = group->source(), descriptor] {
      auto batch = DocumentReadBatch::create(source);

      check(batch.has_value());
      check(batch->metadata().byteExtent == descriptor.extent());
      check(batch->metadata().revision.dataRevision == 1);
      const auto revision = batch->metadata().revision;
      const std::string expected = "\xEF\xBB\xBF"
                                   "a\xCC\x81\r\n\0x\n\ntail\n"s;
      std::string actual;

      for (std::uint64_t offset = 0; offset < descriptor.extent();) {
        const auto page = batch->read({revision, offset, 3, 17});

        check(page.has_value());
        check(!page->bytes().empty() && page->bytes().size() <= 3);

        actual += bytes(*page);
        offset += page->bytes().size();
      }

      check(actual == expected);

      for (const auto offset : {std::uint64_t{2}, std::uint64_t{0}, descriptor.extent() - 2, std::uint64_t{6}}) {
        const auto page = batch->read({revision, offset, 3, 18});

        check(page.has_value());
        check(bytes(*page) == expected.substr(static_cast<std::size_t>(offset), 3));
      }

      check(batch->seal().has_value());
    });
  }

  check(root->usage().bytes == baseline);
}

void largerThanOldSyntaxCutoffAndZeroGroup() {
  auto book = std::make_shared<Document>();
  const std::string line(70000, 'x');

  book->blocks.emplace_back(paragraph(5, {line}));
  book->blocks.emplace_back(paragraph(5, {line, "end"}));
  book->blocks.emplace_back(paragraph(0, {"single"}));
  book->blocks.emplace_back(paragraph(0, {"next"}));
  auto root = budget();
  auto group = CodeGroupSource::create(describe(book), root, {.maxPageBytes = 8192});

  check(group.has_value());
  check(describe(book).extent() > 128 * 1024);
  worker([source = group->source(), &line] {
    auto batch = DocumentReadBatch::create(source);

    check(batch.has_value());

    const auto revision = batch->metadata().revision;
    const auto seam = batch->read({revision, line.size() - 2, 6, 1});
    const auto end = batch->read({revision, 2 * line.size(), 8, 1});

    check(seam.has_value() && bytes(*seam) == "xx\nxxx");
    check(end.has_value() && bytes(*end) == "xend");
    check(batch->seal().has_value());
  });

  const auto single = describe(book, 2);

  check(single.firstBlock() == 2 && single.endBlock() == 3 && single.extent() == 6);
}

void emptyAndExpiredColdSource() {
  auto book = std::make_shared<Document>();

  book->blocks.emplace_back(paragraph(2, {}));
  const auto descriptor = describe(book);
  auto root = budget();
  auto group = CodeGroupSource::create(descriptor, root);

  check(group.has_value() && descriptor.extent() == 0);
  worker([source = group->source()] {
    auto batch = DocumentReadBatch::create(source);

    check(batch.has_value());
    check(batch->metadata().byteExtent == 0);

    const auto page = batch->read({batch->metadata().revision, 0, 4, 1});

    check(page.has_value() && page->bytes().empty());
    check(batch->seal().has_value());
  });

  book.reset();

  // Successful creation with an expired book is also an executable cold-path
  // oracle: creation cannot lock, scan or read document contents.
  auto cold = CodeGroupSource::create(descriptor, root);

  check(cold.has_value());
  worker([source = cold->source()] {
    const auto metadata = source->inspect();
    const auto batch = DocumentReadBatch::create(source);

    check(!metadata && metadata.error().code == SourceError::CLOSED);
    check(!batch && batch.error().code == SourceError::CLOSED);
  });
}

void workerPinEndsAtSeal() {
  const auto uiThread = std::this_thread::get_id();
  std::atomic<bool> deleted{};
  std::atomic<bool> deletedOnWorker{};
  auto book = std::shared_ptr<Document>(new Document, [&](Document *document) {
    deletedOnWorker = std::this_thread::get_id() != uiThread;
    delete document;
    deleted = true;
  });

  book->blocks.emplace_back(paragraph(1, {"retained"}));
  auto root = budget();
  auto group = CodeGroupSource::create(describe(book), root);

  check(group.has_value());
  std::promise<bool> pinned;
  std::promise<void> release;
  auto releaseFuture = release.get_future();
  auto running = std::async(std::launch::async, [source = group->source(), &pinned, &releaseFuture, &deleted] {
    auto batch = DocumentReadBatch::create(source);

    pinned.set_value(batch.has_value());
    releaseFuture.wait();
    check(batch.has_value());

    const auto page = batch->read({batch->metadata().revision, 0, 8, 1});

    check(page.has_value() && bytes(*page) == "retained");
    check(batch->seal().has_value());
    check(deleted);
    const auto gone = source->inspect();

    check(!gone && gone.error().code == SourceError::CLOSED);
  });

  const bool didPin = pinned.get_future().get();
  book.reset();
  const bool held = !deleted;
  release.set_value();
  running.get();
  check(didPin && held);
  check(deleted && deletedOnWorker);
}

void independentSessionCursors() {
  auto book = std::make_shared<Document>();

  book->blocks.emplace_back(paragraph(1, {"0123", "4567", "89"}));
  auto root = budget();
  auto group = CodeGroupSource::create(describe(book), root, {.maxPageBytes = 4});

  check(group.has_value());

  std::latch opened(2);
  const auto operation = [source = group->source(), &opened](std::uint64_t begin) {
    auto batch = DocumentReadBatch::create(source);

    opened.count_down();
    opened.wait();
    check(batch.has_value());

    const auto revision = batch->metadata().revision;
    const std::string expected = "0123456789";

    for (unsigned repeat = 0; repeat < 20; ++repeat) {
      const auto offset = repeat % 2 ? std::uint64_t{0} : begin;
      const auto page = batch->read({revision, offset, 4, repeat + 1});

      check(page.has_value());
      check(bytes(*page) == expected.substr(static_cast<std::size_t>(offset), 4));
    }

    check(batch->seal().has_value());
  };
  auto first = std::async(std::launch::async, operation, std::uint64_t{2});
  auto second = std::async(std::launch::async, operation, std::uint64_t{6});

  first.get();
  second.get();
}

void cancellationInvalidInputAndQuota() {
  auto book = std::make_shared<Document>();

  book->blocks.emplace_back(paragraph(1, {"abcdef"}));
  book->blocks.emplace_back(ImageBlock{});
  std::stop_source stop;

  stop.request_stop();

  worker([book, token = stop.get_token()] {
    const auto cancelled = describeCodeGroup(book, 0, token);
    const auto invalid = describeCodeGroup(book, 1);

    check(!cancelled && cancelled.error() == SourceError::CANCELLED);
    check(!invalid && invalid.error() == SourceError::INVALID_ARGUMENT);
  });
  const auto descriptor = describe(book);

  worker([book, descriptor, token = stop.get_token()] {
    const auto cancelledOffset = descriptor.offset(*book, 0, 0, token);

    check(!cancelledOffset && cancelledOffset.error() == SourceError::CANCELLED);
  });

  auto tiny = budget(8192);
  const auto tinyBaseline = tiny->usage().bytes;
  const auto rejected = CodeGroupSource::create(descriptor, tiny);

  check(!rejected && rejected.error().code == SourceError::WOULD_BLOCK);
  check(tiny->usage().bytes == tinyBaseline);

  auto root = budget();
  const auto baseline = root->usage().bytes;
  const auto badOptions = CodeGroupSource::create(descriptor, root, {.maxPageBytes = 0});

  check(!badOptions && badOptions.error().code == SourceError::INVALID_ARGUMENT);
  check(root->usage().bytes == baseline);
  auto group = CodeGroupSource::create(descriptor, root);

  check(group.has_value());
  worker([source = group->source(), token = stop.get_token()] {
    const auto cancelledBatch = DocumentReadBatch::create(source, token);

    check(!cancelledBatch && cancelledBatch.error().code == SourceError::CANCELLED);
    auto batch = DocumentReadBatch::create(source);

    check(batch.has_value());

    const auto rejectedRead = batch->read({batch->metadata().revision, 0, 3, 1}, token);

    check(!rejectedRead && rejectedRead.error().code == SourceError::CANCELLED);
    check(!batch->seal());
  });
  worker([source = group->source()] {
    auto batch = DocumentReadBatch::create(source);

    check(batch.has_value());

    const auto page = batch->read({batch->metadata().revision, 1, 3, 1});

    check(page.has_value() && bytes(*page) == "bcd");
    check(batch->seal().has_value());
  });

  auto sessionLimited = budget(5 * 4096);
  auto bounded = CodeGroupSource::create(descriptor, sessionLimited);

  check(bounded.has_value());
  const auto retained = sessionLimited->usage().bytes;

  worker([source = bounded->source()] {
    const auto batch = DocumentReadBatch::create(source);

    check(!batch && batch.error().code == SourceError::WOULD_BLOCK);
    check(batch.error().budgetDemand.has_value());
  });

  check(sessionLimited->usage().bytes == retained);
  check(book.use_count() == 1);
}
} // namespace

int main() try {
  descriptorCoordinatesAndBoundaries();
  exactRawSeamsAndRandomReads();
  largerThanOldSyntaxCutoffAndZeroGroup();
  emptyAndExpiredColdSource();
  workerPinEndsAtSeal();
  independentSessionCursors();
  cancellationInvalidInputAndQuota();
  std::cout << "Code-group source: 7 cases passed\n";

  return 0;
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';

  return 1;
}
