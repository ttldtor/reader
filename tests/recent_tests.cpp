// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/recent.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

#ifdef _WIN32
#  define NOMINMAX
#  include <windows.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace reader;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-recents-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create private recent-book fixtures");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root.parent_path() == fs::temp_directory_path() && root.filename().string().starts_with("reader-recents-")) {
      fs::remove_all(root, ignored);
    }
  }

  fs::path root;
};

void write(const fs::path &path, std::string_view value) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);

  output.write(value.data(), static_cast<std::streamsize>(value.size()));
  check(static_cast<bool>(output), "Cannot write recent-book fixture");
}

std::string read(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);

  return {std::istreambuf_iterator<char>(input), {}};
}

template <typename Action> void rejects(Action action, ErrorCode code, const char *message) {
  try {
    action();
  } catch (const ReaderError &error) {
    check(error.code == code, "Recent-book failure has wrong error code");

    return;
  }

  throw std::runtime_error(message);
}

void basics(const fs::path &root) {
  const auto state = root / "new-state";
  const auto first = root / fs::path(u8"книга.fb2");
  const auto second = root / "other.epub";

  write(first, "Original first book");
  write(second, "Original second book");

  RecentStore store(state);

  check(store.load().empty(), "Missing recent history should be empty");
  check(!fs::exists(state), "Loading recent history created state directory");
  store.remember(first, "A <book> & a title", BookFormat::FB2);
  store.remember(second, "Second metadata title", BookFormat::EPUB);

  auto books = RecentStore(state).load();

  check(books.size() == 2 && books[0].path == fs::canonical(second) && books[1].path == fs::canonical(first),
        "Recent books do not retain owning newest-first canonical paths");
  check(books[1].title == "A <book> & a title" && books[0].format == BookFormat::EPUB,
        "Recent metadata/escaping did not roundtrip");

  store.remember(first.parent_path() / "." / first.filename(), "Updated metadata", BookFormat::MOBI);
  books = store.load();

  check(books.size() == 2 && books[0].path == fs::canonical(first) && books[0].title == "Updated metadata" &&
          books[0].format == BookFormat::MOBI,
        "Reopening the same canonical path did not promote/update without duplication");
  check(read(first) == "Original first book", "Remember modified the original book");

  const auto oldPath = books[1].path;

  fs::remove(second);
  books = store.load();
  check(books.size() == 2 && books[1].path == oldPath, "Missing books were silently removed during metadata load");

  const auto folder = root / "comic-folder";

  fs::create_directory(folder);
  store.remember(folder, "Comic metadata", BookFormat::IMAGE_FOLDER);
  books = store.load();
  check(books[0].path == fs::canonical(folder), "Comic folder was not retained");

  const auto a = root / "a";
  const auto b = root / "b";

  fs::create_directory(a);
  fs::create_directory(b);
  write(a / "same.txt", "one");
  write(b / "same.txt", "two");
  store.remember(a / "same.txt", "One", BookFormat::TEXT);
  store.remember(b / "same.txt", "Two", BookFormat::TEXT);
  books = store.load();
  check(books[0].path != books[1].path && books[0].title == "Two" && books[1].title == "One",
        "Different books with equal filenames were conflated");

#ifdef _WIN32
  auto alternate = fs::canonical(a / "same.txt").wstring();

  for (auto &value : alternate) {
    if (value == L's') {
      value = L'S';
    }
  }

  const auto count = books.size();

  store.remember(fs::path(alternate), "Same Windows identity", BookFormat::TEXT);
  check(store.load().size() == count, "Windows path case created a duplicate recent book");
#endif
}

void relocation(const fs::path &root) {
  const auto state = root / "relocated-recents";
  const auto first = root / "recent-old.txt";
  const auto second = root / "recent-newest.txt";
  const auto moved = root / "recent-moved.txt";
  write(first, "first");
  write(second, "second");
  RecentStore store(state);
  store.remember(first, "First", BookFormat::TEXT);
  store.remember(second, "Second", BookFormat::TEXT);
  const auto oldPath = fs::canonical(first);
  fs::rename(first, moved);
  check(store.relocate(oldPath, moved), "recent relocation did not change old path");
  const auto entries = store.load();
  check(entries.size() == 2 && entries[0].title == "Second" && entries[1].title == "First" &&
          entries[1].path == fs::canonical(moved),
        "recent relocation changed metadata or order");
  check(!store.relocate(oldPath, moved), "recent relocation was not idempotent");
  const auto before = read(state / "recent.xml");
  rejects(
    [&] {
      store.relocate(fs::canonical(second), moved);
    },
    ErrorCode::INVALID_DOCUMENT, "recent relocation merged two entries");
  check(read(state / "recent.xml") == before, "recent conflict changed history");
  rejects(
    [&] {
      store.relocate(fs::canonical(second), root / "absent.txt");
    },
    ErrorCode::IO_ERROR, "missing destination accepted");
  check(read(state / "recent.xml") == before, "missing destination changed history");
}

void capacityAndBounds(const fs::path &root) {
  const auto state = root / "bounded-state";
  RecentStore store(state);

  for (unsigned index = 0; index < 25; ++index) {
    const auto book = root / ("capacity-" + std::to_string(index) + ".txt");

    write(book, "Original book");
    store.remember(book, "Title " + std::to_string(index), BookFormat::TEXT);
  }

  const auto books = store.load();

  check(books.size() == DEFAULT_RECENT_BOOKS && books.front().title == "Title 24" && books.back().title == "Title 5",
        "Default recent capacity/order is not bounded to20");
  check(RecentStore(state, 3).load().size() == 3, "Reader-specific recent capacity was ignored on load");

  const auto last = root / "capacity-24.txt";
  const auto before = read(state / "recent.xml");

  rejects(
    [&] {
      store.remember(last, std::string(4097, 'x'), BookFormat::TEXT);
    },
    ErrorCode::INVALID_DOCUMENT, "Excessive title was accepted");
  check(read(state / "recent.xml") == before, "Invalid title replaced valid recent metadata");
  rejects(
    [&] {
      store.remember(last, "Bad\nmetadata", BookFormat::TEXT);
    },
    ErrorCode::INVALID_DOCUMENT, "Control characters were accepted in recent metadata");
  rejects(
    [&] {
      store.remember(last, std::string("bad\xff", 4), BookFormat::TEXT);
    },
    ErrorCode::INVALID_DOCUMENT, "Invalid UTF8 title was accepted");
  rejects(
    [&] {
      store.remember(last, "Bad format", static_cast<BookFormat>(999));
    },
    ErrorCode::INVALID_DOCUMENT, "Unknown format ordinal was accepted");
  rejects(
    [&] {
      store.remember(root / "missing.txt", "Missing", BookFormat::TEXT);
    },
    ErrorCode::IO_ERROR, "Unopened missing path was added to recent books");
  check(read(state / "recent.xml") == before, "Failed remember changed existing history");

  rejects(
    [&] {
      RecentStore invalid(root, 0);
    },
    ErrorCode::INVALID_DOCUMENT, "Zero recent capacity accepted");
  rejects(
    [&] {
      RecentStore invalid(root, 101);
    },
    ErrorCode::INVALID_DOCUMENT, "Unbounded recent capacity accepted");

  RecentStore large(root / "byte-bound", 100);

  for (unsigned index = 0; index < 40; ++index) {
    const auto book = root / ("capacity-" + std::to_string(index % 25) + ".txt");

    large.remember(book, std::string(4000, 'x') + std::to_string(index), BookFormat::TEXT);
  }

  check(fs::file_size(root / "byte-bound/recent.xml") <= 64 * 1024 && large.load().size() < 25,
        "Recent XML byte bound did not evict older metadata");
}

void malformedAndFailure(const fs::path &root) {
  const auto state = root / "bad-state";
  const auto path = state / "recent.xml";

  fs::create_directory(state);

  RecentStore store(state);

  for (const auto text : {"", "<recent", "<recent version='2'/>", "<other/>",
                          "<recent version='1'><book path='relative' title='T' format='1'/></recent>",
                          "<recent version='1'><book path='/absolute' title='T' format='n'/></recent>",
                          "<recent version='1'><unknown/></recent>"}) {
    write(path, text);
    check(store.load().empty(), "Malformed/unknown history was not ignored");
  }

  write(path, std::string(64 * 1024 + 1, 'x'));
  check(store.load().empty(), "Oversized history was parsed");

  const auto book = root / "success.txt";

  write(book, "Original");
  store.remember(book, "Recovery title", BookFormat::TEXT);
  check(store.load().size() == 1, "Good open did not replace invalid recent metadata");

#ifdef _WIN32
  const auto beforeFailure = read(path);

  struct ReadLock {
    explicit ReadLock(const fs::path &value)
        : handle(CreateFileW(value.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr)) {
      check(handle != INVALID_HANDLE_VALUE, "Cannot lock original recent state against atomic replacement");
    }

    ~ReadLock() {
      CloseHandle(handle);
    }

    HANDLE handle;
  };

  {
    ReadLock lock(path);

    rejects(
      [&] {
        store.remember(book, "New title must not replace locked old state", BookFormat::TEXT);
      },
      ErrorCode::IO_ERROR, "Locked previous history was replaced");
  }

  check(read(path) == beforeFailure, "Atomic replacement failure changed valid previous recent metadata");

  for (const auto &entry : fs::directory_iterator(state)) {
    check(entry.path().filename() == "recent.xml", "Failed atomic replacement leaked a temporary file");
  }
#endif

  auto valid = read(path);
  const auto closing = valid.rfind("</recent>");
  const auto member = valid.substr(valid.find("<book"), closing - valid.find("<book"));

  valid.insert(closing, member);
  write(path, valid);
  check(store.load().empty(), "Duplicate identities in malformed history were accepted");

  const auto blocked = root / "blocked-state";

  fs::create_directory(blocked);
  fs::create_directory(blocked / "recent.xml");
  write(blocked / "recent.xml/sentinel", "Original existing state");

  RecentStore blockedStore(blocked);

  rejects(
    [&] {
      blockedStore.remember(book, "Should fail", BookFormat::TEXT);
    },
    ErrorCode::IO_ERROR, "Directory target was replaced instead of reporting I/O failure");
  check(read(blocked / "recent.xml/sentinel") == "Original existing state", "Failure destroyed the old target");

  const auto fakeDirectory = root / "state-is-file";

  write(fakeDirectory, "Keep me");
  rejects(
    [&] {
      RecentStore(fakeDirectory).remember(book, "Should fail", BookFormat::TEXT);
    },
    ErrorCode::IO_ERROR, "Ordinary file was accepted as state directory");
  check(read(fakeDirectory) == "Keep me", "Invalid state directory changed unrelated file");

  for (const auto &entry : fs::directory_iterator(state)) {
    check(entry.path().filename() == "recent.xml", "Recent metadata leaked a temporary file");
  }
}

void caseOnlyRelocation(const fs::path &root) {
  const auto original = root / "case-name.txt";
  const auto renamed = root / "CASE-NAME.txt";
  const auto state = root / "case-state";

  write(original, "case-only book");
  RecentStore store(state);

  store.remember(original, "Preserved title", BookFormat::TEXT);
  const auto previous = fs::canonical(original);

  fs::rename(original, renamed);
  check(store.relocate(previous, renamed), "case-only relocation did not update history spelling");
  const auto result = store.load();

  check(result.size() == 1 && result[0].path.filename() == renamed.filename() && result[0].title == "Preserved title",
        "case-only relocation changed identity or lost the new spelling");
  check(!store.relocate(previous, renamed), "case-only relocation was not idempotent");
}

void sourceFormatRoundtrip(const fs::path &root) {
  const auto source = root / fs::path(u8"исходник.cpp");
  const auto state = root / "source-state";
  write(source, "int value = 42;\n");
  RecentStore(state).remember(source, "Original source file", BookFormat::SOURCE);
  const auto saved = RecentStore(state).load();
  check(saved.size() == 1 && saved.front().format == BookFormat::SOURCE && saved.front().path == fs::canonical(source),
        "Source format and its owning Unicode path did not survive recent-file persistence");
  check(read(source) == "int value = 42;\n", "Source history modified the source file");
}
} // namespace

int main() {
  try {
    Fixtures fixture;

    basics(fixture.root);
    relocation(fixture.root);
    caseOnlyRelocation(fixture.root);
    sourceFormatRoundtrip(fixture.root);
    capacityAndBounds(fixture.root);
    malformedAndFailure(fixture.root);

    std::cout << "Recent-book ownership, MRU, Unicode, metadata bounds and failure preservation passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
