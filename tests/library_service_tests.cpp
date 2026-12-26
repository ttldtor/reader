// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "library_service.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <reader/document.hpp>

namespace {
using namespace reader;

void check(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}

template <class Predicate> void wait(Predicate predicate) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

  while (!predicate()) {
    check(std::chrono::steady_clock::now() < deadline, "Library worker exceeded the test deadline");
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

struct Fixture {
  std::filesystem::path path =
    std::filesystem::temp_directory_path() /
    ("reader-libsvc-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

  Fixture() {
    std::filesystem::create_directories(path / "books");
    // Match store-registered paths even when TEMP uses a Windows short-name alias.
    path = std::filesystem::canonical(path);
  }

  ~Fixture() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }
};

void lifecycle() {
  Fixture fixture;
  const auto database = fixture.path / "state" / "library.sqlite";
  const auto book = fixture.path / "books" / "opaque.fb2";
  const std::string bytes = "<FictionBook><description><title-info><book-title>Needle</book-title>"
                            "<author><first-name>Test</first-name><last-name>Writer</last-name></author>"
                            "</title-info></description><body><p>Original service fixture.</p></body></FictionBook>";
  std::ofstream(book) << bytes;
  std::mutex receivedMutex;
  std::vector<std::shared_ptr<const LibraryState>> received;

  {
    LibraryService service(database);
    const auto initial = service.snapshot();

    check(!std::filesystem::exists(database.parent_path()), "Lazy construction touched persistent state");
    service.observe([&](auto state) {
      std::lock_guard lock(receivedMutex);
      received.push_back(std::move(state));
    });
    service.start();
    wait([&] {
      return !service.snapshot()->busy;
    });
    service.addRoot(fixture.path / "books");
    wait([&] {
      auto state = service.snapshot();
      return !state->busy && state->page->total == 1;
    });
    check(initial->busy && initial->page->total == 0 && initial->roots.empty(),
          "Worker mutated a previously published immutable state");

    LibraryQuery query;
    query.text = "writer";
    const auto generation = service.requestQuery(query);

    wait([&] {
      auto state = service.snapshot();
      return !state->busy && state->queryGeneration == generation;
    });
    check(service.snapshot()->page->books.front().metadata.title == "Needle", "Worker query lost embedded metadata");

    std::uint64_t last{};

    for (unsigned index = 0; index != 32; ++index) {
      query.text = index == 31 ? "no match" : "needle";
      last = service.requestQuery(query);
    }

    wait([&] {
      auto state = service.snapshot();
      return !state->busy && state->queryGeneration == last;
    });
    check(service.snapshot()->page->total == 0, "Last pending query was not admitted coherently");
    service.observe({});

    std::size_t count{};
    {
      std::lock_guard lock(receivedMutex);
      count = received.size();
    }

    query.text = "needle";
    last = service.requestQuery(query);
    wait([&] {
      auto state = service.snapshot();
      return !state->busy && state->queryGeneration == last;
    });
    {
      std::lock_guard lock(receivedMutex);
      check(received.size() == count, "Disconnected observer received new state");
    }
    service.rescan();
    service.cancel();
  }

  std::ifstream input(book);
  const std::string after((std::istreambuf_iterator<char>(input)), {});

  check(after == bytes, "Library service changed a source book");
  check(!received.empty() && received.front()->busy && received.front()->page->total == 0,
        "Initial observer state was delivered after newer results");
}

void setupFailure() {
  Fixture fixture;
  const auto corrupt = fixture.path / "corrupt.sqlite";
  std::ofstream(corrupt) << "Unrelated bytes";
  LibraryService service(corrupt);

  service.start();
  wait([&] {
    return !service.snapshot()->busy;
  });
  check(!service.snapshot()->error.empty(), "Failed setup did not publish an error");
  service.cancel();
}

void rescanIncludesEverySavedRoot() {
  Fixture fixture;
  const auto database = fixture.path / "roots.sqlite";
  std::vector<std::filesystem::path> roots;

  {
    LibraryStore seed(database);

    for (unsigned index = 0; index != 64; ++index) {
      const auto root = fixture.path / "books" / ("root-" + std::to_string(100 + index));

      std::filesystem::create_directory(root);
      std::ofstream(root / "book.fb2") << "<FictionBook><description><title-info><book-title>Original</book-title>"
                                          "</title-info></description></FictionBook>";
      check(seed.scan(root).complete, "Cannot seed bounded registered roots");
      roots.push_back(root);
    }
  }

  std::ofstream(roots.back() / "book.fb2")
    << "<FictionBook><description><title-info>"
       "<book-title>Revised last root</book-title></title-info></description></FictionBook>";
  LibraryService service(database);
  LibraryQuery query;

  query.text = "Revised last root";
  service.requestQuery(query);
  // Admission before start makes the formerly truncated queue deterministic:
  // two explicit roots coexist with a request for all 64 saved roots.
  service.addRoot(roots[0]);
  service.addRoot(roots[1]);
  service.rescan();
  service.start();
  wait([&] {
    const auto state = service.snapshot();
    return !state->busy && state->page->total == 1;
  });
  check(service.snapshot()->roots.size() == 64, "Rescan changed registered root identity");
}

void resolveAndRelinkOnWorker() {
  Fixture fixture;
  const auto database = fixture.path / "downloads.sqlite";
  const auto original = fixture.path / "books" / "source.fb2";
  const auto replacement = fixture.path / "new.fb2";
  std::ofstream(original) << "fixture";
  std::uint64_t id{};
  {
    LibraryStore store(database);
    BookMetadata metadata;
    metadata.title = "Downloaded";
    metadata.format = "FB2";
    id = store.importAcquisition(original, metadata, {"opds", "entry", "https://example.test/opds"});
  }

  LibraryService service(database);
  service.start();
  auto ticket = service.requestResolve(original);
  wait([&] {
    return service.snapshot()->resolveGeneration == ticket;
  });
  auto state = service.snapshot();
  check(state->resolveError.empty() && state->resolvedBook && state->resolvedBook->id == id &&
          state->resolvePath == original && !state->catalogueIdentity.empty(),
        "Worker lookup failed");
  std::filesystem::rename(original, replacement);
  auto relink = service.requestRelink(id, original, replacement);
  wait([&] {
    return service.snapshot()->relinkGeneration == relink && !service.snapshot()->busy;
  });
  state = service.snapshot();
  check(state->relinkError.empty() && state->relinkBookId == id && state->relinkOldPath == original &&
          state->relinkNewPath == replacement,
        "Worker relink failed");
  ticket = service.requestResolve(replacement);
  wait([&] {
    return service.snapshot()->resolveGeneration == ticket;
  });
  state = service.snapshot();
  check(state->resolvedBook && state->resolvedBook->id == id && state->resolvedBook->positionAliases.size() == 1 &&
          state->relinkGeneration == relink && state->relinkError.empty(),
        "Query lost relink result or alias");
  ticket = service.requestResolve(original);
  wait([&] {
    return service.snapshot()->resolveGeneration == ticket;
  });
  state = service.snapshot();
  check(!state->resolvedBook && state->resolvePath == original && state->resolveError.empty(),
        "Missing current-path lookup did not retain request");
}

void relocateOnWorker() {
  Fixture fixture;
  const auto source = fixture.path / "books/worker.fb2";
  const auto target = fixture.path / "worker-moved.fb2";
  const auto database = fixture.path / "state/library.sqlite";
  std::ofstream(source) << "worker relocation fixture";
  std::uint64_t id{};
  {
    LibraryStore store(database);
    BookMetadata metadata;
    metadata.title = "Moved download";
    metadata.format = "FB2";
    id = store.importAcquisition(source, metadata, {"opds", "entry", "https://example.test/opds"});
  }
  LibraryService service(database);
  service.start();
  wait([&] {
    return !service.snapshot()->busy;
  });
  const auto originalState = service.snapshot();
  const auto ticket = service.requestRelocate(id, source, target);
  wait([&] {
    const auto state = service.snapshot();
    return state->relocateGeneration == ticket && !state->busy;
  });
  const auto result = service.snapshot();
  check(result->relocateError.empty() && !result->relocateNeedsRecovery && result->relocateBookId == id &&
          result->relocateOldPath == source && result->relocateNewPath == target && std::filesystem::exists(target) &&
          !std::filesystem::exists(source),
        "Worker relocation did not publish a settled result");
  check(originalState->relocateGeneration == 0, "Worker mutated an old relocation snapshot");
  const auto lookup = service.requestResolve(target);
  wait([&] {
    return service.snapshot()->resolveGeneration == lookup;
  });
  check(service.snapshot()->resolvedBook && service.snapshot()->resolvedBook->id == id &&
          service.snapshot()->relocateGeneration == ticket,
        "Query discarded move identity or completion");
}

void downloadedAvailability() {
  Fixture fixture;
  const auto database = fixture.path / "downloads.sqlite";
  const auto file = fixture.path / "books" / "one.fb2";
  std::ofstream(file) << "fixture";
  {
    LibraryStore store(database);
    BookMetadata metadata;
    metadata.title = "Downloaded";
    metadata.format = "FB2";
    store.importAcquisition(file, metadata, {"opds", "entry", "https://example.test/opds"});
  }
  LibraryService service(database);
  service.start();
  LibraryQuery query;
  query.downloadedOnly = true;
  const auto refresh = [&] {
    const auto generation = service.requestQuery(query);
    wait([&] {
      const auto state = service.snapshot();
      return !state->busy && state->queryGeneration == generation;
    });
    return service.snapshot();
  };
  const auto initial = refresh();
  check(initial->page->total == 1 && initial->page->books[0].locations[0].available, "Downloaded file not available");
  std::filesystem::remove(file);
  const auto missing = refresh();
  check(missing->page->total == 1 && !missing->page->books[0].locations[0].available,
        "Removed download not marked missing");
  check(initial->page->books[0].locations[0].available, "Published snapshot mutated after refresh");
  std::ofstream(file) << "fixture";
  check(refresh()->page->books[0].locations[0].available, "Restored download not detected");
}

} // namespace

int main() {
  try {
    relocateOnWorker();
    downloadedAvailability();
    resolveAndRelinkOnWorker();
    std::cout << "Service lifecycle" << std::endl;
    lifecycle();
    std::cout << "Service setup failure" << std::endl;
    setupFailure();
    std::cout << "Service full rescan queue" << std::endl;
    rescanIncludesEverySavedRoot();
    std::cout << "Library service ownership, lazy I/O, coherent queries and retirement passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
