// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../src/state_lease.hpp"
#include "reader/bookmarks.hpp"
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <pugixml.hpp>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;
using namespace reader;

namespace {
void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void write(const fs::path &path, const std::string &data) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);

  output << data;
  check(static_cast<bool>(output), "fixture write failed");
}

std::string read(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);

  check(static_cast<bool>(input), "fixture read failed");

  return {std::istreambuf_iterator<char>(input), {}};
}

void replace(std::string &text, const std::string &from, const std::string &to) {
  const auto at = text.find(from);

  check(at != std::string::npos, "fixture replacement missing");
  text.replace(at, from.size(), to);
}

template <typename Function> void fails(Function action, const char *message) {
  bool failed{};

  try {
    action();
  } catch (const ReaderError &) {
    failed = true;
  }

  check(failed, message);
}

struct Fixture {
  fs::path root;
  fs::path state;
  fs::path file;

  Fixture() {
    static std::atomic<unsigned> sequence{};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();

    root =
      fs::temp_directory_path() / ("reader-bookmark-tests-" + std::to_string(stamp) + "-" + std::to_string(sequence++));
    state = root / "state";
    file = root / "book.txt";
    fs::create_directory(root);
    write(file, "unchanged source bytes\n");
  }

  ~Fixture() {
    std::error_code ignored;

    fs::remove_all(root, ignored);
  }

  BookmarkBook book(const fs::path &path = {}) const {
    BookmarkBook result;

    result.path = path.empty() ? file : path;
    result.expectedSize = fs::is_directory(result.path) ? 0 : fs::file_size(result.path);
    result.expectedModified = fs::last_write_time(result.path).time_since_epoch().count();

    return result;
  }

  fs::path data() const {
    return state / "bookmarks.xml";
  }
};

BookmarkBook managed(BookmarkBook book, std::uint64_t publication = 1,
                     std::string catalogue = "0123456789abcdef0123456789abcdef") {
  book.managed = BookmarkManagedIdentity{std::move(catalogue), publication};

  return book;
}

void copyVersion(const fs::path &from, const fs::path &to) {
  const auto modified = fs::last_write_time(from);

  fs::copy_file(from, to);
  fs::last_write_time(to, modified);
}

void crudAndIds() {
  Fixture f;
  BookmarkStore store(f.state);
  const auto book = f.book();

  check(store.list(book).empty(), "missing state must list empty");

  const auto first = store.add(book, "Глава <два> & заметки", "Строка 1\nСтрока 2", {});
  const auto second = store.add(book, "Second", "", {});
  const auto loaded = BookmarkStore(f.state).list(book);

  check(first != 0 && second > first && loaded.size() == 2, "durable CRUD identifiers");
  check(loaded[0].title == "Глава <два> & заметки" && loaded[0].excerpt == "Строка 1\nСтрока 2",
        "UTF8/XML text must round-trip");
  check(store.rename(book, first, "Renamed"), "rename existing mark");
  check(BookmarkStore(f.state).list(book)[0].title == "Renamed", "rename survives restart");
  check(store.erase(book, first) && !store.erase(book, first), "delete must reject stale IDs");
  check(!store.rename(book, first, "stale"), "rename stale ID must be a no-op");
  check(store.erase(book, second), "delete last mark");

  const auto next = BookmarkStore(f.state).add(book, "After empty", "", {});

  check(next > second, "IDs must not reset after deleting all marks");

  const auto other = f.root / "other.txt";

  write(other, "other source");

  const auto otherBook = f.book(other);
  const auto otherId = store.add(otherBook, "Other", "", {});
  const auto before = read(f.data());

  check(otherId > next && !store.erase(book, otherId) && !store.rename(otherBook, next, "wrong"),
        "foreign IDs must not modify another book");
  check(read(f.data()) == before, "missing ID operations must preserve exact prior bytes");
  check(store.list(otherBook).front().id == otherId, "other-book mark preserved");
}

void logicalVariants() {
  Fixture f;
  BookmarkStore store(f.state);
  const auto book = f.book();
  ReadingPosition text;

  text.anchor = {7, 0.25};
  text.textByteOffset = 1234;
  text.blockLayoutVersion = 1;
  text.alignment = Alignment::JUSTIFY;
  text.columns = 110;
  text.images = false;
  store.add(book, "Text byte", "", text);

  ReadingPosition source;
  BookmarkPresentation sourceContext;

  source.sourceByteOffset = 987654;
  sourceContext.view = BookmarkView::SOURCE;
  sourceContext.encoding = TextEncoding::SHIFT_JIS;
  sourceContext.textMode = TextMode::LITERAL;
  store.add(book, "Source byte", "", source, sourceContext);

  ReadingPosition generated;

  generated.generatedImageFraction = 65536;
  generated.blockLayoutVersion = 1;
  store.add(book, "Generated graphic", "", generated);

  ReadingPosition page;

  page.pageId = "pages/002.png";
  page.comicFingerprint = 981;
  page.pageView.fit = PageFit::WIDTH;
  page.pageView.zoomPercent = 175;
  page.pageView.offsetX = 23;
  page.pageView.offsetY = 45;
  store.add(book, "Fixed page", "", page);

  BookmarkPresentation table;

  table.view = BookmarkView::TABLE;
  table.encoding = TextEncoding::WINDOWS_1251;
  table.table = TableBookmarkPosition{456, 9};
  store.add(book, "Table", "", {}, table);

  const auto marks = BookmarkStore(f.state).list(book);

  check(marks.size() == 5 && marks[0].position.textByteOffset == 1234 && marks[0].position.blockLayoutVersion == 1 &&
          marks[0].position.anchor.block == 7 && marks[0].position.alignment == Alignment::JUSTIFY &&
          marks[0].position.columns == 110 && !marks[0].position.images,
        "text/layout position must round-trip through shared codec");
  check(marks[1].position.sourceByteOffset == 987654 && marks[1].presentation.view == BookmarkView::SOURCE &&
          marks[1].presentation.encoding == TextEncoding::SHIFT_JIS &&
          marks[1].presentation.textMode == TextMode::LITERAL,
        "source representation and codec preserved");
  check(marks[2].position.generatedImageFraction == 65536 && marks[2].position.blockLayoutVersion == 1,
        "generated-image mark preserved");
  check(marks[3].position.pageId == page.pageId && marks[3].position.comicFingerprint == 981 &&
          marks[3].position.pageView.fit == PageFit::WIDTH && marks[3].position.pageView.zoomPercent == 175 &&
          marks[3].position.pageView.offsetX == 23 && marks[3].position.pageView.offsetY == 45,
        "fixed-page identity, zoom and pan preserved");
  check(marks[4].presentation.table && marks[4].presentation.table->record == 456 &&
          marks[4].presentation.table->column == 9,
        "logical table coordinates preserved");
}

void invalidValuesAndLimits() {
  Fixture f;
  BookmarkLimits limits;

  limits.maxBookmarks = 1;
  limits.maxTitleBytes = 16;
  limits.maxExcerptBytes = 16;

  BookmarkStore store(f.state, limits);
  const auto book = f.book();

  fails(
    [&] {
      store.add(book, "  \t ", "", {});
    },
    "blank title rejected");
  fails(
    [&] {
      store.add(book, std::string("bad\0title", 9), "", {});
    },
    "embedded NUL rejected");
  fails(
    [&] {
      store.add(book, std::string("\xed\xa0\x80", 3), "", {});
    },
    "UTF8 surrogate rejected");
  fails(
    [&] {
      store.add(book, "Good", std::string("\xc0\xaf", 2), {});
    },
    "overlong UTF8 rejected");
  fails(
    [&] {
      store.add(book, std::string(17, 'a'), "", {});
    },
    "title byte bound enforced");
  fails(
    [&] {
      store.add(book, "Good", std::string(17, 'a'), {});
    },
    "excerpt byte bound enforced");

  ReadingPosition bad;

  bad.anchor.fraction = std::numeric_limits<double>::quiet_NaN();
  fails(
    [&] {
      store.add(book, "NaN", "", bad);
    },
    "nonfinite position rejected");

  BookmarkPresentation context;

  context.view = BookmarkView::TABLE;
  fails(
    [&] {
      store.add(book, "No coordinates", "", {}, context);
    },
    "TABLE requires coordinates");
  context.view = BookmarkView::READING;
  context.encoding = static_cast<TextEncoding>(999);
  fails(
    [&] {
      store.add(book, "Invalid codec", "", {}, context);
    },
    "unknown encoding rejected");

  const auto id = store.add(book, "One", "", {});
  const auto before = read(f.data());

  fails(
    [&] {
      store.add(book, "Two", "", {});
    },
    "per-book count bound enforced");
  fails(
    [&] {
      store.rename(book, id, std::string(17, 'a'));
    },
    "rename title byte bound enforced");
  check(read(f.data()) == before, "invalid values must preserve previous state");

  BookmarkLimits tiny;

  tiny.maxStateBytes = before.size() - 1;
  fails(
    [&] {
      (void)BookmarkStore(f.state, tiny).list(book);
    },
    "oversized persisted input rejected before parsing");
  check(read(f.data()) == before, "oversized persisted state preserved");

  Fixture fresh;

  tiny.maxStateBytes = 16;
  fails(
    [&] {
      BookmarkStore(fresh.state, tiny).add(fresh.book(), "One", "", {});
    },
    "bounded output writer must reject oversized serialization");
  check(!fs::exists(fresh.data()), "failed initial serialization must not create a state file");
  check(fs::exists(fresh.state / "bookmarks.xml.lock"), "failed mutation must retain persistent lease sidecar");
}

void staleAndMalformedState() {
  Fixture f;
  BookmarkStore store(f.state);
  const auto book = f.book();

  store.add(book, "Keep", "", {});

  const auto before = read(f.data());
  const auto oldTime = fs::last_write_time(f.file);

  write(f.file, "changed bytes and changed size");
  fails(
    [&] {
      store.add(book, "stale source", "", {});
    },
    "loaded stale source must reject mutation");
  fails(
    [&] {
      (void)store.list(f.book());
    },
    "stored stale source must not silently reset");
  check(read(f.data()) == before, "stale source preserves prior data");
  write(f.file, "unchanged source bytes\n");
  fs::last_write_time(f.file, oldTime);

  for (const auto &malformed :
       {std::string("<bookmarks version=\"1\""), std::string("<bookmarks version=\"9\" next_id=\"1\"/>"),
        std::string("<bookmarks version=\"1\" next_id=\"0\"/>")}) {
    write(f.data(), malformed);
    fails(
      [&] {
        store.add(book, "Never reset", "", {});
      },
      "malformed state must reject mutation");
    check(read(f.data()) == malformed, "malformed bytes must survive failed mutation");
  }

  auto unknown = before;

  replace(unknown, "next_id=", "unknown=\"must preserve\" next_id=");
  write(f.data(), unknown);
  fails(
    [&] {
      store.erase(book, 1);
    },
    "unknown field must not be silently discarded");
  check(read(f.data()) == unknown, "unknown XML field preserved");

  auto mixedCoordinates = before;

  replace(mixedCoordinates, "<position version=\"2\"", "<position text_byte=\"123\" version=\"2\"");
  write(f.data(), mixedCoordinates);
  fails(
    [&] {
      store.rename(book, 1, "Never drop coordinate");
    },
    "coordinate fields inconsistent with their position version must reject rewrite");
  check(read(f.data()) == mixedCoordinates, "conflicting coordinate fields must survive failed mutation");

  auto exhausted = before;

  replace(exhausted, "next_id=\"2\"", "next_id=\"18446744073709551615\"");
  write(f.data(), exhausted);
  fails(
    [&] {
      store.add(book, "Never wrap", "", {});
    },
    "ID exhaustion must fail without reuse");
  check(read(f.data()) == exhausted, "ID exhaustion preserves high-water and all marks");
}

void managedRelocation() {
  Fixture f;
  BookmarkStore store(f.state);
  const auto initial = f.book();
  const auto id = store.add(initial, "Before registration", "snippet", {});
  const auto moved = f.root / "renamed.txt";

  fs::rename(f.file, moved);

  auto current = managed(f.book(moved));

  current.legacyPaths.push_back(initial.path);

  const auto migrated = store.list(current);

  check(migrated.size() == 1 && migrated[0].id == id, "explicit old path must migrate without changing IDs");
  check(store.rename(current, id, "After registration"), "managed mark remains mutable after import");

  const auto copied = f.root / "copy-move.txt";

  copyVersion(moved, copied);
  fs::remove(moved);
  current.path = copied;
  current.legacyPaths.push_back(moved);

  check(BookmarkStore(f.state).list(current).front().title == "After registration",
        "managed state must survive copy/delete relocation with preserved size and timestamp");

  auto differentCatalogue = managed(f.book(copied), 1, "abcdef0123456789abcdef0123456789");

  check(store.list(differentCatalogue).empty(), "publication IDs must be scoped to catalogue identity");

  const auto other = store.add(differentCatalogue, "Other catalogue", "", {});

  check(!store.erase(current, other) && store.list(current).front().id == id,
        "different catalogue IDs cannot erase another book's marks");

  const auto xml = read(f.data());

  check(xml.find("source=\"library:") != std::string::npos, "managed logical mark must use publication key");
}

void driveLetterAliases() {
#ifdef _WIN32
  Fixture f;
  const auto mixedCase = f.root / "MiXeD-book.txt";

  fs::rename(f.file, mixedCase);

  const auto initial = f.book(mixedCase);
  const auto canonical = fs::canonical(initial.path).generic_u8string();
  auto previous = initial.path.native();

  // UNC temporary roots have no DOS drive spelling to exercise.
  if (previous.size() < 2 || previous[1] != L':') {
    return;
  }

  if (previous[0] >= L'A' && previous[0] <= L'Z') {
    previous[0] = static_cast<wchar_t>(previous[0] - L'A' + L'a');
  }

  BookmarkStore store(f.state);
  const auto id = store.add(initial, "Drive alias", "", {});
  const auto moved = f.root / "current.txt";

  fs::rename(mixedCase, moved);

  auto current = managed(f.book(moved));

  current.legacyPaths.emplace_back(previous);

  const auto marks = store.list(current);

  check(marks.size() == 1 && marks[0].id == id && marks[0].title == "Drive alias",
        "lowercase DOS drive legacy alias must migrate the original mark");

  pugi::xml_document document;
  const auto xml = read(f.data());

  check(static_cast<bool>(document.load_string(xml.c_str())), "migrated alias state must remain valid XML");

  const std::string expected(canonical.begin(), canonical.end());
  bool exactAlias{};

  for (const auto alias : document.child("bookmarks").child("book").children("alias")) {
    exactAlias = exactAlias || alias.child_value() == expected;
  }

  check(exactAlias, "drive normalization must preserve all remaining mixed-case path components");
  check(BookmarkStore(f.state).list(current).front().id == id, "drive alias migration must survive restart");
#endif
}

void occupiedAliasesAndReusedPaths() {
  Fixture f;
  BookmarkStore store(f.state);
  const auto old = f.book();
  const auto id = store.add(old, "Owned original", "", {});
  const auto destination = f.root / "destination.txt";

  copyVersion(f.file, destination);

  auto current = managed(f.book(destination));

  current.legacyPaths.push_back(f.file);
  check(store.list(current).empty(), "occupied old path must not import a different file with equal size/time");

  const auto before = read(f.data());

  check(before.find("Owned original") != std::string::npos, "skipped alias must preserve original record");
  fs::remove(f.file);
  check(store.list(current).front().id == id, "missing explicitly owned alias can import its path record");

  // A reused path must never route to a managed record based on a historical alias or metadata.
  copyVersion(destination, f.file);

  auto reused = f.book();

  check(store.list(reused).empty(), "unmanaged reused path must not expose managed bookmarks");

  const auto newId = store.add(reused, "Different file at old path", "", {});

  check(newId > id && store.list(current).front().id == id,
        "new fallback identity must preserve old managed record and consume a fresh ID");
}

void conflictingAliases() {
  Fixture f;
  BookmarkStore store(f.state);
  const auto second = f.root / "second.txt";
  const auto target = f.root / "target.txt";

  copyVersion(f.file, second);
  copyVersion(f.file, target);
  store.add(f.book(), "First legacy", "", {});
  store.add(f.book(second), "Conflicting legacy", "", {});
  fs::remove(f.file);
  fs::remove(second);

  auto current = managed(f.book(target));

  current.legacyPaths = {f.file, second};

  const auto before = read(f.data());

  fails(
    [&] {
      (void)store.list(current);
    },
    "conflicting explicit legacy states must block migration");
  check(read(f.data()) == before, "conflicting alias migration must preserve every record");
}

void managedPathConflict() {
  Fixture f;
  BookmarkStore store(f.state);
  const auto registered = managed(f.book());

  store.add(registered, "Managed mark", "", {});
  store.add(f.book(), "Explicit path mark", "", {});

  const auto before = read(f.data());

  fails(
    [&] {
      (void)store.list(registered);
    },
    "managed/path conflict must not hide the new path state");
  fails(
    [&] {
      store.add(registered, "Never overwrite", "", {});
    },
    "managed/path conflict must block mutation");
  check(read(f.data()) == before, "managed/path conflict must preserve both records exactly");
  check(store.list(f.book()).front().title == "Explicit path mark", "conflicting path record remains readable");
}

void directoryComic() {
  Fixture f;
  const auto directory = f.root / "comic";
  const auto relocated = f.root / "comic renamed";

  fs::create_directory(directory);
  write(directory / "01.png", "placeholder image bytes");

  BookmarkStore store(f.state);
  auto book = managed(f.book(directory));
  ReadingPosition position;

  position.pageId = "01.png";
  position.comicFingerprint = 77;

  const auto id = store.add(book, "Comic page", "", position);

  fs::rename(directory, relocated);
  book.path = relocated;
  check(store.list(book).front().id == id && book.expectedSize == 0, "managed directory comic survives rename");
}

void leaseAndConcurrentUpdates() {
  Fixture f;
  BookmarkStore first(f.state);
  BookmarkStore second(f.state);
  const auto book = f.book();

  first.add(book, "Initial", "", {});

  const auto before = read(f.data());

  {
    const detail::StateFileLease external(f.data());
    const auto started = std::chrono::steady_clock::now();

    fails(
      [&] {
        second.add(book, "Busy", "", {});
      },
      "another OS lease must reject mutation");
    fails(
      [&] {
        (void)second.list(book);
      },
      "another OS lease must reject import/read transaction");
    check(std::chrono::steady_clock::now() - started < std::chrono::seconds(1), "lease must be nonblocking");
    check(read(f.data()) == before, "lease contention preserves previous state");
  }

  check(fs::exists(f.state / "bookmarks.xml.lock"), "lease sidecar must survive release");

  std::atomic<bool> start{};
  std::exception_ptr failure;
  std::mutex mutex;
  const auto writer = [&](int worker) {
    try {
      BookmarkStore independent(f.state);

      while (!start.load()) {
        std::this_thread::yield();
      }

      for (int item = 0; item < 12; ++item) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        for (;;) {
          try {
            independent.add(book, "Worker " + std::to_string(worker) + " mark " + std::to_string(item), "", {});

            break;
          } catch (const ReaderError &error) {
            if (error.code != ErrorCode::IO_ERROR || std::chrono::steady_clock::now() >= deadline) {
              throw;
            }

            std::this_thread::yield();
          }
        }
      }
    } catch (...) {
      const std::lock_guard lock(mutex);

      failure = std::current_exception();
    }
  };

  std::thread left(writer, 1);
  std::thread right(writer, 2);

  start = true;
  left.join();
  right.join();

  if (failure) {
    std::rethrow_exception(failure);
  }

  const auto marks = BookmarkStore(f.state).list(book);

  check(marks.size() == 25, "independent concurrent instances must not lose committed updates");

  for (std::size_t index = 1; index < marks.size(); ++index) {
    check(marks[index].id > marks[index - 1].id, "concurrent committed IDs must stay monotonic and unique");
  }
}

void atomicFailure() {
#ifdef _WIN32
  Fixture f;
  BookmarkStore store(f.state);
  const auto book = f.book();
  const auto first = store.add(book, "Keep prior state", "", {});
  const auto before = read(f.data());
  const auto handle = CreateFileW(f.data().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

  check(handle != INVALID_HANDLE_VALUE, "cannot hold fixture replacement guard");

  try {
    fails(
      [&] {
        store.add(book, "Replacement denied", "", {});
      },
      "atomic replacement must report failure");
    check(read(f.data()) == before, "failed atomic replacement must preserve exact prior bytes");
  } catch (...) {
    CloseHandle(handle);

    throw;
  }

  CloseHandle(handle);

  const auto next = store.add(book, "After write failure", "", {});

  check(next == first + 1, "failed write must not consume or corrupt persisted next ID");

  for (const auto &entry : fs::directory_iterator(f.state)) {
    check(entry.path().filename().string().find(".tmp-") == std::string::npos,
          "failed replacement must remove its temporary file");
  }
#endif
}
} // namespace

int main() {
  try {
    crudAndIds();
    logicalVariants();
    invalidValuesAndLimits();
    staleAndMalformedState();
    managedRelocation();
    driveLetterAliases();
    occupiedAliasesAndReusedPaths();
    conflictingAliases();
    managedPathConflict();
    directoryComic();
    leaseAndConcurrentUpdates();
    atomicFailure();
    std::cout << "Bookmark CRUD, logical variants, relocation, bounded failures and concurrent updates passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
