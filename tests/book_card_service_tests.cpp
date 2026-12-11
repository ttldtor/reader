// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "book_card_service.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>

namespace {
std::atomic<bool> failWorkerAllocation{};
std::atomic<bool> allocationFailed{};
const std::thread::id MAIN_THREAD = std::this_thread::get_id();
} // namespace

// A single allocation is rejected only on the owned worker after its busy publication.
void *operator new(std::size_t size) {
  if (std::this_thread::get_id() != MAIN_THREAD && failWorkerAllocation.exchange(false)) {
    allocationFailed = true;
    throw std::bad_alloc();
  }
  if (void *memory = std::malloc(size ? size : 1))
    return memory;
  throw std::bad_alloc();
}

void *operator new[](std::size_t size) {
  return ::operator new(size);
}

void operator delete(void *memory) noexcept {
  std::free(memory);
}

void operator delete[](void *memory) noexcept {
  std::free(memory);
}

void operator delete(void *memory, std::size_t) noexcept {
  std::free(memory);
}

void operator delete[](void *memory, std::size_t) noexcept {
  std::free(memory);
}

namespace {
using namespace reader;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

struct Observer {
  std::mutex mutex;
  std::condition_variable changed;
  std::shared_ptr<const BookCardState> latest;
  bool armOnBusy{};

  void receive(std::shared_ptr<const BookCardState> state) {
    {
      std::lock_guard lock(mutex);
      latest = std::move(state);
      if (armOnBusy && latest->busy) {
        armOnBusy = false;
        failWorkerAllocation = true;
      }
    }
    changed.notify_all();
  }

  std::shared_ptr<const BookCardState> wait(std::uint64_t generation, bool busy = false) {
    std::unique_lock lock(mutex);
    check(changed.wait_for(lock, 10s,
                           [&] {
                             return latest && latest->generation == generation && latest->busy == busy;
                           }),
          "Timed out waiting for the requested card generation");
    return latest;
  }
};

OpdsEntry remote(std::string title) {
  OpdsEntry entry;
  entry.id = "urn:fixture";
  entry.metadata.title = std::move(title);
  entry.metadata.authors.push_back("Example Author");
  entry.description = "One\nTwo";
  entry.links.push_back(
    {"https://example.invalid/book", "application/epub+zip", "", "http://opds-spec.org/acquisition/open-access"});
  entry.links.push_back(
    {"https://example.invalid/duplicate", "application/epub+zip", "", "http://opds-spec.org/acquisition/open-access"});
  entry.links.push_back({"https://example.invalid/rtf", "application/rtf", "", "http://opds-spec.org/acquisition"});
  return entry;
}

void tests() {
  const auto path =
    fs::temp_directory_path() /
    ("reader-card-fixture-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".fb2");
  const std::string source = "<?xml version='1.0'?><FictionBook xmlns='http://www.gribuser.ru/xml/fictionbook/2.0'>"
                             "<description><title-info><book-title>Embedded</book-title>"
                             "<annotation><p>Fixture description</p></annotation></title-info></description>"
                             "<body><section><p>Text</p></section></body></FictionBook>";
  {
    std::ofstream file(path, std::ios::binary);
    file << source;
    check(bool(file), "Fixture write failed");
  }
  try {
    Observer observer;
    {
      BookCardService service;
      service.observe([&](std::shared_ptr<const BookCardState> state) {
        observer.receive(std::move(state));
      });
      LibraryBook book;
      book.metadata.title = "Indexed title";
      book.metadata.format = "FB2";
      book.locations.push_back({path, true});
      const auto localGeneration = service.local(book, false);
      const auto local = observer.wait(localGeneration);
      check(local->details.metadata.title == "Indexed title" && local->details.description == "Fixture description" &&
              local->local == path && local->formats == std::vector<std::string>{"FB2"},
            "Local details or indexed metadata lost");

      book.locations.clear();
      const auto missing = observer.wait(service.local(book));
      check(missing->details.metadata.title == "Indexed title" && !missing->notice.empty() && missing->local.empty(),
            "Missing copy did not preserve metadata");

      book.locations.push_back({path.parent_path() / "reader-card-nonexistent.fb2", true});
      const auto inaccessible = observer.wait(service.local(book));
      check(inaccessible->details.metadata.title == "Indexed title" && !inaccessible->notice.empty(),
            "File read error did not preserve indexed metadata");

      const auto first = service.remote(remote("Remote one"));
      const auto remoteState = observer.wait(first);
      check(remoteState->details.description == "One\nTwo" &&
              remoteState->details.metadata.authors[0] == "Example Author" &&
              remoteState->formats == std::vector<std::string>({"EPUB", "RTF"}) && !remoteState->details.cover,
            "Remote metadata, description or formats lost");
      check(!remoteState->busy && remoteState->notice.empty(), "Remote without a cover unexpectedly accessed network");

      std::uint64_t last{};
      for (int i = 0; i != 30; ++i)
        last = service.remote(remote(i == 29 ? "Latest" : "Obsolete"), false);
      const auto final = observer.wait(last);
      check(final->details.metadata.title == "Latest" && final->generation > first,
            "Superseded request replaced the latest result");
      service.cancel();
      const auto afterCancel = observer.wait(service.remote(remote("After cancel"), false));
      check(afterCancel->details.metadata.title == "After cancel", "Cancel prevented a later request");

      {
        std::lock_guard lock(observer.mutex);
        observer.armOnBusy = true;
      }
      const auto failedGeneration = service.remote(remote("Failure metadata"), false);
      const auto failed = observer.wait(failedGeneration);
      check(allocationFailed && !failWorkerAllocation && !failed->notice.empty() &&
              failed->details.metadata.title == "Failure metadata",
            "Worker allocation failure did not publish the owning fallback");
      const auto recovered = observer.wait(service.remote(remote("Recovered"), false));
      check(recovered->details.metadata.title == "Recovered" && recovered->notice.empty(),
            "Worker did not recover after an allocation failure");
      check(failed->details.metadata.title == "Failure metadata", "Older snapshot was mutated");
      service.observe({});
    }
    std::ifstream input(path, std::ios::binary);
    check(std::string(std::istreambuf_iterator<char>(input), {}) == source, "Book bytes changed");
    input.close();
    fs::remove(path);
  } catch (...) {
    std::error_code ignored;
    fs::remove(path, ignored);
    throw;
  }
}
} // namespace

int main() {
  try {
    tests();
    std::cout << "Book card service tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
