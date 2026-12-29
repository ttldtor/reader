// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../src/state_lease.hpp"
#include "reader/bookmarks.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <pugixml.hpp>
#include <sstream>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#  include <winioctl.h>
#endif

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

// The alias always lives inside its owning Fixture. Remove the link before Fixture cleanup.
struct DirectoryAlias {
  fs::path path;
  bool linked{};

  DirectoryAlias(fs::path link, const fs::path &target) : path(std::move(link)) {
    retarget(target);
  }

  ~DirectoryAlias() {
    if (linked) {
#ifdef _WIN32
      RemoveDirectoryW(path.c_str());
#else
      std::error_code ignored;
      fs::remove(path, ignored);
#endif
    }
  }

  void retarget(const fs::path &target) {
    if (linked) {
#ifdef _WIN32
      check(RemoveDirectoryW(path.c_str()) != 0, "fixture junction removal failed");
#else
      check(fs::remove(path), "fixture symlink removal failed");
#endif
      linked = false;
    }

#ifdef _WIN32
    constexpr std::size_t MAX_JUNCTION_CHARS = 4096;

    struct MountPointData {
      DWORD tag{IO_REPARSE_TAG_MOUNT_POINT};
      WORD length{};
      WORD reserved{};
      WORD substituteOffset{};
      WORD substituteLength{};
      WORD printOffset{};
      WORD printLength{};
      std::array<wchar_t, MAX_JUNCTION_CHARS> pathBuffer{};
    } data;

    const auto name = L"\\??\\" + fs::canonical(target).native();

    check(name.size() + 2 <= data.pathBuffer.size(), "fixture junction target exceeds bound");
    std::copy(name.begin(), name.end(), data.pathBuffer.begin());
    data.substituteLength = static_cast<WORD>(name.size() * sizeof(wchar_t));
    data.printOffset = static_cast<WORD>((name.size() + 1) * sizeof(wchar_t));

    constexpr auto HEADER_BYTES = offsetof(MountPointData, substituteOffset);
    const auto total = offsetof(MountPointData, pathBuffer) + (name.size() + 2) * sizeof(wchar_t);

    data.length = static_cast<WORD>(total - HEADER_BYTES);
    check(fs::create_directory(path), "fixture junction directory creation failed");

    const auto handle =
      CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);

    if (handle == INVALID_HANDLE_VALUE) {
      RemoveDirectoryW(path.c_str());
      check(false, "fixture junction handle failed");
    }

    DWORD returned{};
    const bool created = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, static_cast<DWORD>(total), nullptr, 0,
                                         &returned, nullptr) != 0;

    CloseHandle(handle);

    if (!created) {
      RemoveDirectoryW(path.c_str());
      check(false, "fixture junction reparse point failed");
    }
#else
    fs::create_directory_symlink(target, path);
#endif
    linked = true;
  }
};

std::string openedField(const std::string &xml, const char *value) {
  pugi::xml_document document;

  check(static_cast<bool>(document.load_string(xml.c_str())), "fixture opened-path XML parse failed");

  auto book = document.child("bookmarks").child("book");

  if (value) {
    auto attribute = book.attribute("opened_path");

    if (!attribute) {
      attribute = book.append_attribute("opened_path");
    }

    attribute.set_value(value);
  } else {
    book.remove_attribute("opened_path");
  }

  std::ostringstream output;

  document.save(output, "", pugi::format_raw);

  return output.str();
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
  const auto initialCanonical = fs::canonical(initial.path);
  const auto id = store.add(initial, "Before registration", "snippet", {});
  const auto moved = f.root / "renamed.txt";

  fs::rename(f.file, moved);

  auto current = managed(f.book(moved));

  current.legacyPaths.push_back(initial.path);

  const auto migrated = store.list(current);

  if (migrated.size() != 1 || migrated[0].id != id) {
    std::cerr << "Bookmark migration fixture: opened=" << initial.path << " canonical=" << initialCanonical
              << " current=" << current.path << " current_canonical=" << fs::canonical(current.path)
              << " legacy=" << current.legacyPaths.front() << "\n"
              << read(f.data()) << "\n";
  }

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

  auto spelling = fs::path(previous).generic_u8string();

  spelling.front() = canonical.front();

  const std::string expected(spelling.begin(), spelling.end());
  bool exactAlias{};

  for (const auto alias : document.child("bookmarks").child("book").children("alias")) {
    exactAlias = exactAlias || alias.child_value() == expected;
  }

  check(exactAlias, "drive normalization must preserve all remaining mixed-case path components");
  const auto restarted = BookmarkStore(f.state).list(current);

  check(restarted.size() == 1 && restarted[0].id == id, "drive alias migration must survive restart");
#endif
}

void openedPathProvenance() {
  for (const bool includeCanonical : {false, true}) {
    Fixture f;
    const auto physical = f.root / "Physical";

    fs::create_directory(physical);
    copyVersion(f.file, physical / "Book.txt");

    DirectoryAlias alias(f.root / "Opened", physical);
    BookmarkStore store(f.state);
    const auto initial = f.book(alias.path / "Book.txt");
    const auto canonical = fs::canonical(initial.path);
    const auto id = store.add(initial, "Proven original", "", {});
    const auto moved = physical / "moved.txt";

    fs::rename(canonical, moved);

    auto current = managed(f.book(moved));

    current.legacyPaths = {initial.path};

    if (includeCanonical) {
      current.legacyPaths.push_back(canonical);
    }

    const auto marks = store.list(current);

    check(marks.size() == 1 && marks[0].id == id, "opened spelling and canonical match must deduplicate one migration");
    check(read(f.data()).find("opened_path=") == std::string::npos,
          "managed migration must clear unmanaged provenance");
    const auto restarted = BookmarkStore(f.state).list(current);

    check(restarted.size() == 1 && restarted[0].title == "Proven original", "provenance import survives restart");
  }
}

void retargetedOpenedParent() {
  Fixture f;
  const auto original = f.root / "Original";
  const auto replacement = f.root / "Replacement";

  fs::create_directory(original);
  fs::create_directory(replacement);
  copyVersion(f.file, original / "book.txt");

  DirectoryAlias alias(f.root / "Opened", original);
  BookmarkStore store(f.state);
  const auto initial = f.book(alias.path / "book.txt");
  const auto canonical = fs::canonical(initial.path);
  const auto id = store.add(initial, "Original owner", "", {});

  fs::rename(original / "book.txt", original / "moved.txt");
  copyVersion(original / "moved.txt", replacement / "book.txt");
  alias.retarget(replacement);

  auto different = managed(f.book(alias.path / "book.txt"));

  different.legacyPaths = {initial.path};

  const auto before = read(f.data());

  check(store.list(different).empty(), "retargeted opened parent must not import another book with equal size/time");
  check(read(f.data()) == before, "retargeted opened-parent rejection preserves original bytes");

  auto current = managed(f.book(original / "moved.txt"));

  current.legacyPaths = {canonical};

  const auto restored = store.list(current);

  check(restored.size() == 1 && restored[0].id == id, "explicit original canonical path remains importable");
}

void occupiedCanonicalProvenance() {
  Fixture f;
  const auto physical = f.root / "Physical";

  fs::create_directory(physical);
  copyVersion(f.file, physical / "book.txt");

  DirectoryAlias alias(f.root / "Opened", physical);
  BookmarkStore store(f.state);
  const auto initial = f.book(alias.path / "book.txt");

  store.add(initial, "Canonical owner", "", {});
  fs::rename(physical / "book.txt", physical / "moved.txt");
  copyVersion(physical / "moved.txt", physical / "book.txt");

  auto current = managed(f.book(physical / "moved.txt"));

  current.legacyPaths = {initial.path};

  const auto before = read(f.data());

  check(store.list(current).empty(), "occupied canonical provenance cannot import an equal-version different file");
  check(read(f.data()) == before, "occupied canonical source preserves its prior state");
}

void legacyAndConflictingProvenance() {
  for (const bool canonicalAlias : {false, true}) {
    Fixture f;
    const auto physical = f.root / "Physical";

    fs::create_directory(physical);
    copyVersion(f.file, physical / "book.txt");

    DirectoryAlias alias(f.root / "Opened", physical);
    BookmarkStore store(f.state);
    const auto initial = f.book(alias.path / "book.txt");
    const auto canonical = fs::canonical(initial.path);
    const auto id = store.add(initial, "Legacy record", "", {});

    write(f.data(), openedField(read(f.data()), nullptr));
    fs::rename(canonical, physical / "moved.txt");

    auto current = managed(f.book(physical / "moved.txt"));

    current.legacyPaths = {canonicalAlias ? canonical : initial.path};

    const auto before = read(f.data());
    const auto marks = store.list(current);

    check(canonicalAlias ? marks.size() == 1 && marks[0].id == id : marks.empty(),
          "legacy records without provenance import only an explicit canonical key");

    if (!canonicalAlias) {
      check(read(f.data()) == before, "unproven legacy spelling preserves original bytes");
    }
  }

  Fixture f;
  const auto physical = f.root / "Physical";

  fs::create_directory(physical);
  copyVersion(f.file, physical / "first.txt");
  copyVersion(f.file, physical / "second.txt");

  DirectoryAlias alias(f.root / "Opened", physical);
  BookmarkStore store(f.state);
  const auto first = f.book(alias.path / "first.txt");
  const auto second = f.book(alias.path / "second.txt");

  store.add(first, "First provenance", "", {});
  store.add(second, "Second provenance", "", {});
  fs::rename(physical / "first.txt", physical / "moved.txt");
  fs::remove(physical / "second.txt");

  auto current = managed(f.book(physical / "moved.txt"));

  current.legacyPaths = {first.path, second.path};

  const auto before = read(f.data());

  fails(
    [&] {
      (void)store.list(current);
    },
    "conflicting provenance candidates must reject migration");
  check(read(f.data()) == before, "conflicting provenance keeps all records and IDs");
}

void managedOpenedConflict() {
  Fixture f;
  const auto physical = f.root / "Physical";

  fs::create_directory(physical);
  copyVersion(f.file, physical / "book.txt");

  DirectoryAlias alias(f.root / "Opened", physical);
  BookmarkStore store(f.state);
  const auto initial = f.book(alias.path / "book.txt");

  store.add(initial, "Path provenance", "", {});
  fs::rename(physical / "book.txt", physical / "moved.txt");

  auto current = managed(f.book(physical / "moved.txt"));

  store.add(current, "Existing managed", "", {});
  current.legacyPaths = {initial.path};

  const auto before = read(f.data());

  fails(
    [&] {
      (void)store.list(current);
    },
    "existing managed identity must detect an explicit provenance conflict");
  check(read(f.data()) == before, "managed/provenance conflict preserves both records and IDs");
}

void leafAliasOwnership() {
  Fixture f;
  const auto original = f.root / "OriginalComic";
  const auto replacement = f.root / "DifferentComic";

  fs::create_directory(original);
  fs::create_directory(replacement);

  const auto modified = fs::last_write_time(original);

  DirectoryAlias alias(f.root / "LeafLink", original);
  BookmarkStore store(f.state);
  const auto initial = f.book(alias.path);

  store.add(initial, "Comic leaf owner", "", {});
  fs::rename(original, f.root / "MovedComic");
  fs::last_write_time(replacement, modified);
  alias.retarget(replacement);

  auto different = managed(f.book(alias.path));

  different.legacyPaths = {initial.path};
  check(different.expectedSize == 0 && different.expectedModified == initial.expectedModified,
        "leaf-retarget adversary must retain identical directory size and modification time");

  const auto before = read(f.data());

  check(store.list(different).empty(), "retargeted leaf link must not hijack same-version comic bookmarks");
  check(read(f.data()) == before, "leaf-retarget rejection preserves original bytes");
  check(before.find("opened_path=") == std::string::npos,
        "leaf-link spellings must not be captured as parent provenance");

  const auto bytes = alias.path.generic_u8string();
  const std::string unsupported(bytes.begin(), bytes.end());
  const auto malformed = openedField(before, unsupported.c_str());

  write(f.data(), malformed);
  fails(
    [&] {
      (void)store.list(different);
    },
    "persisted different-leaf provenance must be rejected on read");
  check(read(f.data()) == malformed, "unsupported persisted leaf provenance must remain byte-identical");
}

void malformedOpenedAndRelativeSources() {
  Fixture f;
  BookmarkStore relativeStore(f.root / "relative-state");
  const auto relative = fs::relative(f.file, fs::current_path());
  const auto relativeBook = f.book(relative.empty() ? f.file : relative);
  const auto relativeId = relativeStore.add(relativeBook, "Relative source", "", {});

  const auto relativeMarks = relativeStore.list(relativeBook);

  check(relativeMarks.size() == 1 && relativeMarks[0].id == relativeId,
        "relative source inputs retain canonical-key behavior");

  const auto physical = f.root / "Physical";

  fs::create_directory(physical);
  copyVersion(f.file, physical / "book.txt");

  DirectoryAlias openedAlias(f.root / "Opened", physical);
  BookmarkStore store(f.state);
  const auto book = f.book(openedAlias.path / "book.txt");
  const auto id = store.add(book, "Malformed provenance fixture", "", {});

  const auto before = read(f.data());

  for (const auto &value : {std::string{}, std::string("relative/file"), std::string(32769, 'x')}) {
    const auto bad = openedField(before, value.c_str());

    write(f.data(), bad);
    fails(
      [&] {
        store.rename(book, id, "Never rewrite");
      },
      "malformed opened provenance must reject mutation");
    check(read(f.data()) == bad, "malformed provenance bytes survive failed mutation");
  }

  auto duplicate = before;

  replace(duplicate, "<book key=", "<book opened_path=\"relative\" key=");
  write(f.data(), duplicate);
  fails(
    [&] {
      store.erase(book, id);
    },
    "duplicate opened provenance must reject mutation");
  check(read(f.data()) == duplicate, "duplicate provenance preserves original bytes");
  write(f.data(), before);

  const auto target = f.root / "Target";

  fs::create_directories(target / "child");
  copyVersion(f.file, target / "book.txt");

  DirectoryAlias alias(f.root / "Shortcut", target / "child");
  const auto nonnormal = f.book(alias.path / ".." / "book.txt");

  store.add(nonnormal, "Nonnormal source", "", {});
  check(!store.list(nonnormal).empty(), "non-normal source inputs remain usable");

  pugi::xml_document document;
  const auto xml = read(f.data());

  check(static_cast<bool>(document.load_string(xml.c_str())), "source provenance state must parse");

  for (const auto record : document.child("bookmarks").children("book")) {
    if (const auto opened = record.attribute("opened_path")) {
      const auto bytes = std::u8string_view(reinterpret_cast<const char8_t *>(opened.value()),
                                            std::char_traits<char>::length(opened.value()));
      const std::string key = record.attribute("key").value();
      const auto canonical = std::u8string_view(reinterpret_cast<const char8_t *>(key.data() + 5), key.size() - 5);

      check(fs::equivalent(fs::path(bytes), fs::path(canonical)), "persisted normalized spelling must name its source");
    }
  }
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
    openedPathProvenance();
    retargetedOpenedParent();
    occupiedCanonicalProvenance();
    legacyAndConflictingProvenance();
    managedOpenedConflict();
    leafAliasOwnership();
    malformedOpenedAndRelativeSources();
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
