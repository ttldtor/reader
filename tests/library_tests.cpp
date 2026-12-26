// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/library_file_operation.hpp"
#include "reader/document.hpp"
#include "reader/library.hpp"
#include <array>
#include <barrier>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sqlite3.h>
#include <stdexcept>
#include <stop_token>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#ifdef _WIN32
#  define NOMINMAX
#  include <windows.h>
#endif

namespace {
using namespace reader;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

template <class Function> void rejected(Function function, const char *message) {
  bool caught = false;

  try {
    function();
  } catch (const ReaderError &) {
    caught = true;
  }

  check(caught, message);
}

class Fixtures {
public:
  Fixtures()
      : path(std::filesystem::temp_directory_path() /
             ("reader-library-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    std::filesystem::create_directories(path / "books");
    // Match store-registered paths even when TEMP uses a Windows short-name alias.
    path = std::filesystem::canonical(path);
  }

  ~Fixtures() {
    std::error_code error;

    std::filesystem::remove_all(path, error);
  }

  void book(const std::filesystem::path &relative, std::string title = "Shared title") const {
    std::ofstream file(path / "books" / relative, std::ios::binary);

    file << "<?xml version='1.0' encoding='utf-8'?><FictionBook xmlns='http://www.gribuser.ru/xml/fictionbook/2.0'>"
            "<description><title-info><genre>science</genre><author><first-name>ЁЛЕНА</first-name>"
            "<last-name>ПЕТРОВА</last-name></author><book-title>"
         << title
         << "</book-title><lang>ru</lang><sequence name='Series' number='2'/></title-info>"
            "<publish-info><isbn>123-45</isbn></publish-info></description><body><section><p>Body</p>"
            "</section></body></FictionBook>";
  }

  std::filesystem::path path;
};

void owningValueMoves() {
  static_assert(!std::is_nothrow_move_constructible_v<LibraryBook>);
  static_assert(!std::is_nothrow_move_constructible_v<LibraryPage>);
  static_assert(std::is_nothrow_move_assignable_v<LibraryBook>);
  static_assert(std::is_nothrow_move_assignable_v<LibraryPage>);

  LibraryBook original;

  original.id = 42;
  original.metadata.title = "Owned title";
  original.metadata.authors.push_back("Owned author");
  original.metadata.identifiers.push_back({"ISBN", "123"});
  original.locations.push_back({"own.fb2", true, 12, 34});
  original.sources.push_back({"local", "own.fb2", "own.fb2"});

  auto copied = original;

  copied.metadata.title = "Copied title";
  check(original.metadata.title == "Owned title", "Book copy shares mutable metadata");

  LibraryBook moved(std::move(copied));

  check(moved.id == 42 && moved.metadata.title == "Copied title" && moved.metadata.authors.size() == 1 &&
          moved.metadata.identifiers.size() == 1 && moved.locations.size() == 1 && moved.sources.size() == 1,
        "Book move constructor lost owned data");

  LibraryBook assigned;

  assigned.id = 7;
  assigned.metadata.title = "Previous title";
  assigned.locations.push_back({"previous.fb2", false, 1, 2});
  assigned.sources.push_back({"local", "previous.fb2", "previous.fb2"});
  assigned = std::move(moved);
  check(assigned.id == 42 && assigned.metadata.title == "Copied title" && moved.id == 7 &&
          moved.metadata.title == "Previous title" && moved.locations[0].path == "previous.fb2" &&
          moved.sources[0].id == "previous.fb2",
        "Book move assignment did not exchange all owning data");

  LibraryPage page;

  page.total = 8;
  page.books.push_back(std::move(assigned));

  auto pageCopy = page;

  pageCopy.books[0].metadata.title = "Page copy";
  check(page.books[0].metadata.title == "Copied title", "Page copy shares mutable books");

  LibraryPage pageMove(std::move(pageCopy));
  LibraryPage pageAssigned;

  pageAssigned.total = 3;
  pageAssigned.books.push_back(original);
  pageAssigned = std::move(pageMove);
  check(pageAssigned.total == 8 && pageAssigned.books[0].metadata.title == "Page copy" && pageMove.total == 3 &&
          pageMove.books[0].metadata.title == "Owned title",
        "Page move operations lost ownership or total");
}

void relinkPreservesPublicationAndProvenance() {
  Fixtures fixture;
  fixture.book("download.fb2", "Same title");
  fixture.book("other.fb2", "Same title");
  const auto oldPath = std::filesystem::canonical(fixture.path / "books/download.fb2");
  const auto otherPath = std::filesystem::canonical(fixture.path / "books/other.fb2");
  const auto replacement = fixture.path / "outside.fb2";
  const auto database = fixture.path / "library.sqlite";
  std::filesystem::last_write_time(otherPath, std::filesystem::last_write_time(oldPath));
  BookMetadata metadata;
  metadata.title = "Provider title";
  metadata.format = "FB2";
  const LibrarySource source{
    "opds", "provider-entry", "https://example.test/opds", "https://example.test/acquire", "application/fb2", ""};
  std::uint64_t id{};
  std::string identity;

  {
    LibraryStore store(database);
    id = store.importAcquisition(oldPath, metadata, source);
    identity = store.identity();
    check(store.scan(fixture.path / "books").complete, "Cannot index relink fixtures");
    check(store.findByPath(oldPath)->id == id, "Current location lookup failed");
    rejected(
      [&] {
        store.relink(id, oldPath, otherPath);
      },
      "Existing old file accepted");
    std::filesystem::rename(oldPath, replacement);
    rejected(
      [&] {
        store.relink(id, oldPath, otherPath);
      },
      "An indexed destination was accepted");
    rejected(
      [&] {
        store.relink(id + 1, oldPath, replacement);
      },
      "Incorrect publication ID was accepted");
    store.relink(id, oldPath, replacement);
    check(!store.findByPath(oldPath), "Historical position alias became current path identity");
    const auto book = store.findByPath(replacement);
    check(book && book->id == id && book->metadata.title == "Provider title" && book->positionAliases.size() == 1 &&
            book->positionAliases[0] == oldPath,
          "Relink lost publication, provider title or historical location");
    const auto acquisition = store.findAcquisition(source.uri, source.id, metadata.format);
    check(acquisition && acquisition->id == id && acquisition->locations[0].path == replacement &&
            acquisition->sources.size() == 2 && acquisition->sources[1].acquisitionUri == source.acquisitionUri,
          "Relink lost OPDS provenance");
    LibraryQuery downloads;
    downloads.downloadedOnly = true;
    check(store.query(downloads).total == 1, "Relink removed downloaded publication");
    check(store.scan(fixture.path / "books").complete, "Scan after relink failed");
    check(store.findByPath(replacement)->id == id && store.query({}).total == 2,
          "Scan duplicated or removed relinked publication");
  }

  {
    LibraryStore reopened(database);
    const auto book = reopened.findByPath(replacement);
    check(reopened.identity() == identity && book && book->id == id && book->positionAliases.size() == 1 &&
            reopened.findAcquisition(source.uri, source.id, metadata.format)->id == id,
          "Relink identity, aliases or provenance did not survive restart");
    fixture.book("download.fb2", "Another publication");
    check(!reopened.findByPath(oldPath), "Historical path automatically matched replacement content");
    check(reopened.scan(fixture.path / "books").complete, "Cannot index the reused old path");
    const auto reused = reopened.findByPath(oldPath);
    const auto original = reopened.findByPath(replacement);
    check(reused && reused->id != id && original && original->positionAliases.empty(),
          "Alias assigned to another publication was exposed for position migration");
  }
}

void migrateVersionTwoAliases() {
  Fixtures fixture;
  const auto database = fixture.path / "v2.sqlite";
  std::string identity;
  {
    LibraryStore store(database);
    identity = store.identity();
  }
  sqlite3 *db = nullptr;
  const auto name = database.u8string();
  check(sqlite3_open(reinterpret_cast<const char *>(name.c_str()), &db) == SQLITE_OK,
        "Cannot open version-two migration fixture");
  const auto changed = sqlite3_exec(
    db, "DROP TABLE file_operations; DROP TABLE position_aliases; PRAGMA user_version=2;", nullptr, nullptr, nullptr);
  sqlite3_close(db);
  check(changed == SQLITE_OK, "Cannot prepare version-two migration fixture");
  LibraryStore migrated(database);
  check(migrated.identity() == identity, "Version-two migration changed catalogue identity");
}

void relinkRejectsMismatchedCandidate() {
  Fixtures fixture;
  fixture.book("original.fb2");
  const auto oldPath = std::filesystem::canonical(fixture.path / "books/original.fb2");
  const auto renamed = fixture.path / "renamed.fb2";
  const auto wrong = fixture.path / "wrong.fb2";
  LibraryStore store(fixture.path / "library.sqlite");
  check(store.scan(fixture.path / "books").complete, "Cannot index original book");
  const auto id = store.findByPath(oldPath)->id;
  std::filesystem::rename(oldPath, renamed);
  std::ofstream(wrong) << "not the same book";
  rejected(
    [&] {
      store.relink(id, oldPath, wrong);
    },
    "Mismatched candidate accepted");
  check(store.findByPath(oldPath)->id == id && !store.findByPath(renamed),
        "Rejected relink changed catalogue identity");
  store.relink(id, oldPath, renamed);
}

class JournalDatabase {
public:
  explicit JournalDatabase(const std::filesystem::path &path) {
    const auto name = path.u8string();
    check(sqlite3_open(reinterpret_cast<const char *>(name.c_str()), &db_) == SQLITE_OK, "Cannot open journal fixture");
    sqlite3_busy_timeout(db_, 200);
  }

  ~JournalDatabase() {
    sqlite3_close(db_);
  }

  JournalDatabase(const JournalDatabase &) = delete;
  JournalDatabase &operator=(const JournalDatabase &) = delete;

  void sql(const char *text) {
    check(sqlite3_exec(db_, text, nullptr, nullptr, nullptr) == SQLITE_OK, "Cannot update journal fixture");
  }

  std::int64_t count() {
    sqlite3_stmt *statement{};
    check(sqlite3_prepare_v2(db_, "SELECT count(*) FROM file_operations", -1, &statement, nullptr) == SQLITE_OK,
          "Cannot inspect journal fixture");
    check(sqlite3_step(statement) == SQLITE_ROW, "Cannot read journal fixture count");
    const auto result = sqlite3_column_int64(statement, 0);
    sqlite3_finalize(statement);
    return result;
  }

  void prepare(std::uint64_t id, const std::filesystem::path &oldPath, const std::filesystem::path &newPath) {
    const auto token = reader::detail::libraryFileIdentity(oldPath);
    check(token.has_value(), "Missing journal fixture source");
    const auto oldText = oldPath.generic_u8string(), newText = newPath.generic_u8string();
    sqlite3_stmt *statement{};
    check(sqlite3_prepare_v2(
            db_,
            "INSERT INTO file_operations(slot,publication,old_path,new_path,file_token,size,modified,case_only) "
            "VALUES(1,?,?,?,?,?,?,?)",
            -1, &statement, nullptr) == SQLITE_OK,
          "Cannot prepare interrupted journal");
    sqlite3_bind_int64(statement, 1, static_cast<sqlite3_int64>(id));
    sqlite3_bind_text(statement, 2, reinterpret_cast<const char *>(oldText.c_str()), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 3, reinterpret_cast<const char *>(newText.c_str()), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 4, token->c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 5, static_cast<sqlite3_int64>(std::filesystem::file_size(oldPath)));
    sqlite3_bind_int64(statement, 6, std::filesystem::last_write_time(oldPath).time_since_epoch().count());
    sqlite3_bind_int(statement, 7, reader::detail::libraryCaseOnlyRename(oldPath, newPath));
    const auto result = sqlite3_step(statement);
    sqlite3_finalize(statement);
    check(result == SQLITE_DONE, "Cannot retain interrupted journal");
  }

  void copyState(std::uint64_t id, const std::filesystem::path &oldPath, const std::filesystem::path &newPath,
                 const std::filesystem::path &temporary, std::string_view phase, std::string_view key,
                 std::string_view copied, bool catalogued = false) {
    prepare(id, oldPath, newPath);
    const auto tempText = temporary.generic_u8string();
    sqlite3_stmt *statement{};
    check(sqlite3_prepare_v2(
            db_, "UPDATE file_operations SET kind='copy',phase=?,temp_path=?,temp_key=?,copy_token=? WHERE slot=1", -1,
            &statement, nullptr) == SQLITE_OK,
          "Cannot prepare copy journal fixture");
    sqlite3_bind_text(statement, 1, phase.data(), static_cast<int>(phase.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 2, reinterpret_cast<const char *>(tempText.c_str()), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 3, key.data(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 4, copied.data(), static_cast<int>(copied.size()), SQLITE_TRANSIENT);
    const auto result = sqlite3_step(statement);
    sqlite3_finalize(statement);
    check(result == SQLITE_DONE, "Cannot write copy journal fixture");
    if (catalogued) {
      const auto target = newPath.generic_u8string();
      check(sqlite3_prepare_v2(db_, "UPDATE local_locations SET path=?,root=NULL WHERE publication=?", -1, &statement,
                               nullptr) == SQLITE_OK,
            "Cannot prepare cleanup catalogue fixture");
      sqlite3_bind_text(statement, 1, reinterpret_cast<const char *>(target.c_str()), -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(statement, 2, static_cast<sqlite3_int64>(id));
      const auto changed = sqlite3_step(statement);
      sqlite3_finalize(statement);
      check(changed == SQLITE_DONE, "Cannot write cleanup catalogue fixture");
    }
  }

private:
  sqlite3 *db_{};
};

std::string fileBytes(const std::filesystem::path &path) {
  std::ifstream stream(path, std::ios::binary);
  check(stream.is_open(), "Cannot open fixture book for byte comparison");

  std::string contents{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};

  check(!stream.bad(), "Cannot read fixture book for byte comparison");

  return contents;
}

void relocatePreservesIdentity() {
  Fixtures fixture;
  fixture.book("source.fb2", "Embedded original title");
  const auto source = std::filesystem::canonical(fixture.path / "books/source.fb2");
  const auto destination = fixture.path / std::filesystem::path(u8"renamed-книга.fb2");
  const auto database = fixture.path / "library.sqlite";
  const auto contents = fileBytes(source);
  const auto token = reader::detail::libraryFileIdentity(source);
  std::uint64_t id{};
  {
    LibraryStore store(database);
    BookMetadata metadata;
    metadata.title = "Provider title";
    metadata.format = "FB2";
    LibrarySource origin{"opds", "entry", "https://example.test/opds"};
    id = store.importAcquisition(source, metadata, origin);
    store.relocate(id, source, destination);
    check(!std::filesystem::exists(source) && fileBytes(destination) == contents &&
            reader::detail::libraryFileIdentity(destination) == token,
          "Move changed file bytes or native identity");
    const auto acquired = store.findAcquisition(origin.uri, origin.id, metadata.format);
    check(acquired && acquired->id == id && acquired->locations[0].path == destination &&
            acquired->positionAliases.size() == 1 && !store.hasPendingRelocation(),
          "Move lost OPDS identity or left a journal");
    check(store.scan(fixture.path / "books").complete && store.query({}).total == 1,
          "Rescan duplicated or removed explicitly moved book");
  }
  LibraryStore restarted(database);
  check(restarted.findByPath(destination)->id == id && !restarted.findByPath(source), "Move did not survive restart");

  std::ofstream(fixture.path / "books/fallback.txt") << "Original literal text.";
  check(restarted.scan(fixture.path / "books").complete, "Cannot scan fallback title fixture");
  const auto fallback = std::filesystem::canonical(fixture.path / "books/fallback.txt");
  const auto fallbackBook = restarted.findByPath(fallback);
  const auto fallbackTarget = fixture.path / "changed-title.txt";
  restarted.relocate(fallbackBook->id, fallback, fallbackTarget);
  check(restarted.findByPath(fallbackTarget)->metadata.title == "changed-title",
        "Move failed to refresh filename fallback title");
}

void relocateRejectsUnsafeInputs() {
  Fixtures fixture;
  fixture.book("source.fb2");
  fixture.book("occupied.fb2");
  const auto source = std::filesystem::canonical(fixture.path / "books/source.fb2");
  const auto occupied = std::filesystem::canonical(fixture.path / "books/occupied.fb2");
  const auto target = fixture.path / "destination.fb2";
  LibraryStore store(fixture.path / "library.sqlite");
  store.scan(fixture.path / "books");
  const auto id = store.findByPath(source)->id;
  const auto sourceBytes = fileBytes(source), occupiedBytes = fileBytes(occupied);
  rejected(
    [&] {
      store.relocate(id, source, occupied);
    },
    "Move overwrote an existing destination");
  check(fileBytes(source) == sourceBytes && fileBytes(occupied) == occupiedBytes && !store.hasPendingRelocation(),
        "Rejected destination changed either book");
  rejected(
    [&] {
      store.relocate(id + 100, source, target);
    },
    "Move accepted another publication");
  const auto modified = std::filesystem::last_write_time(source);
  std::filesystem::last_write_time(source, modified + std::chrono::seconds(1));
  rejected(
    [&] {
      store.relocate(id, source, target);
    },
    "Move accepted a changed source version");
  std::filesystem::last_write_time(source, modified);
  LibraryStore memory(":memory:");
  memory.scan(fixture.path / "books");
  rejected(
    [&] {
      memory.relocate(memory.findByPath(source)->id, source, target);
    },
    "No-state catalogue moved a book");
  check(std::filesystem::exists(source) && !std::filesystem::exists(target), "Rejected move changed filesystem");

#ifdef _WIN32
  {
    Fixtures destinationFixture;
    std::filesystem::create_directory(destinationFixture.path / "nested");
    const auto nestedTarget = destinationFixture.path / "nested" / "target.fb2";
    reader::detail::LibraryFileMove operation(source, nestedTarget);
    const auto movedAncestor =
      destinationFixture.path.parent_path() / (destinationFixture.path.filename().native() + std::wstring(L"-renamed"));
    const bool renamed = MoveFileExW(destinationFixture.path.c_str(), movedAncestor.c_str(), 0) != 0;
    if (renamed) {
      // Restore only this owned fixture if a host violates the expected sharing contract.
      check(MoveFileExW(movedAncestor.c_str(), destinationFixture.path.c_str(), 0) != 0,
            "Unexpected ancestor move could not restore its owned fixture");
    }
    check(!renamed && std::filesystem::exists(source) && !std::filesystem::exists(nestedTarget),
          "Native move did not hold destination ancestors against replacement");
  }
#endif

  // Construct before the target appears: perform() must still provide atomic no-replace.
  {
    reader::detail::LibraryFileMove operation(source, target);
    std::ofstream(target) << "late conflicting destination";
    rejected(
      [&] {
        operation.perform();
      },
      "Native no-replace ignored a late destination");
    check(!operation.hasMoved(), "Late destination race moved the source");
  }
  // Native ownership intentionally denies DELETE sharing on Windows. Compare bytes
  // after releasing that owner rather than mistaking an incompatible read open for damage.
  check(fileBytes(target) == "late conflicting destination" && fileBytes(source) == sourceBytes,
        "Late destination race damaged either file");
  std::filesystem::remove(target);

  std::error_code symlinkError;
  const auto alias = fixture.path / "source-link.fb2";
  std::filesystem::create_symlink(source, alias, symlinkError);
  if (!symlinkError) {
    rejected(
      [&] {
        reader::detail::LibraryFileMove operation(alias, target);
      },
      "Native move followed a source symlink");
  }
#ifdef _WIN32
  const auto lock = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  check(lock != INVALID_HANDLE_VALUE, "Cannot open foreign-lock fixture");
  bool locked = false;
  try {
    store.relocate(id, source, target);
  } catch (const ReaderError &) {
    locked = true;
  }
  CloseHandle(lock);
  check(locked && !store.hasPendingRelocation() && std::filesystem::exists(source), "Foreign lock was ignored");
#endif
}

void relocateJournalRecovery() {
  for (const bool changedAfterMove : {false, true}) {
    Fixtures fixture;
    fixture.book("source.fb2");
    const auto source = std::filesystem::canonical(fixture.path / "books/source.fb2");
    const auto target = fixture.path / "moved.fb2";
    const auto database = fixture.path / "library.sqlite";
    const auto contents = fileBytes(source);
    std::uint64_t id{};
    {
      LibraryStore store(database);
      store.scan(fixture.path / "books");
      id = store.findByPath(source)->id;
      JournalDatabase journal(database);
      // Force failure only after the native rename and before catalogue completion.
      journal.sql("CREATE TRIGGER stop_move BEFORE UPDATE OF path ON local_locations BEGIN SELECT "
                  "RAISE(ABORT,'injected completion fault'); END;");
      rejected(
        [&] {
          store.relocate(id, source, target);
        },
        "Injected DB completion failure did not stop move");
      check(!std::filesystem::exists(source) && fileBytes(target) == contents && store.hasPendingRelocation(),
            "Uncertain move did not retain its recovery journal");
      journal.sql("DROP TRIGGER stop_move;");
    }
    if (changedAfterMove) {
      std::ofstream(target, std::ios::app) << "changed after crash";
      rejected(
        [&] {
          LibraryStore restarted(database);
        },
        "Recovery accepted changed contents with the same native file ID");
      JournalDatabase journal(database);
      check(journal.count() == 1 && fileBytes(target).ends_with("changed after crash"),
            "Ambiguous recovery changed a file or removed its evidence");
    } else {
      // A foreign file at the former path must survive exact-ID recovery at the destination.
      std::ofstream(source) << "unrelated replacement";
      LibraryStore restarted(database);
      check(restarted.findByPath(target)->id == id && fileBytes(source) == "unrelated replacement" &&
              fileBytes(target) == contents && !restarted.hasPendingRelocation() && !restarted.recoveryNotice().empty(),
            "Recovery lost the moved book or touched a replacement source");
    }
  }

  for (const bool destinationConflict : {false, true}) {
    Fixtures fixture;
    fixture.book("source.fb2");
    const auto source = std::filesystem::canonical(fixture.path / "books/source.fb2");
    const auto target = fixture.path / "pending.fb2";
    const auto database = fixture.path / "library.sqlite";
    std::uint64_t id{};
    {
      LibraryStore store(database);
      store.scan(fixture.path / "books");
      id = store.findByPath(source)->id;
      JournalDatabase journal(database);
      journal.prepare(id, source, target);
      // Retain a pending operation from the shipped stage-three schema through migration.
      journal.sql("ALTER TABLE file_operations DROP COLUMN kind;"
                  "ALTER TABLE file_operations DROP COLUMN phase;"
                  "ALTER TABLE file_operations DROP COLUMN temp_path;"
                  "ALTER TABLE file_operations DROP COLUMN temp_key;"
                  "ALTER TABLE file_operations DROP COLUMN copy_token; PRAGMA user_version=4;");
    }
    if (destinationConflict) {
      std::ofstream(target) << "unrelated destination";
      rejected(
        [&] {
          LibraryStore restarted(database);
        },
        "Ambiguous prepared journal was silently cleared");
      JournalDatabase journal(database);
      check(journal.count() == 1 && fileBytes(target) == "unrelated destination" && std::filesystem::exists(source),
            "Ambiguous prepared recovery changed a file");
    } else {
      LibraryStore restarted(database);
      check(restarted.findByPath(source)->id == id && !std::filesystem::exists(target) &&
              !restarted.hasPendingRelocation(),
            "Prepared-before-native recovery should keep the original file");
    }
  }
}

std::filesystem::path otherVolumeRoot() {
  std::filesystem::path otherRoot;
#ifdef _WIN32
  const auto required = GetEnvironmentVariableW(L"READER_MOVE_OTHER_VOLUME_ROOT", nullptr, 0);
  if (required != 0) {
    std::wstring value(required, L'\0');
    const auto length = GetEnvironmentVariableW(L"READER_MOVE_OTHER_VOLUME_ROOT", value.data(), required);
    check(length > 0 && length < required, "Other-volume fixture environment changed while reading");
    value.resize(length);
    otherRoot = std::move(value);
  }
#else
  if (const auto *value = std::getenv("READER_MOVE_OTHER_VOLUME_ROOT"); value && *value) {
    otherRoot = value;
  }
#endif
  return otherRoot;
}

void relocateCaseOnlyAndCrossVolume() {
#ifdef _WIN32
  Fixtures caseFixture;
  caseFixture.book("case.fb2");
  const auto caseSource = std::filesystem::canonical(caseFixture.path / "books/case.fb2");
  const auto caseTarget = caseSource.parent_path() / "CASE.fb2";
  const auto caseDatabase = caseFixture.path / "library.sqlite";
  std::uint64_t id{};
  {
    LibraryStore store(caseDatabase);
    store.scan(caseFixture.path / "books");
    id = store.findByPath(caseSource)->id;
    JournalDatabase journal(caseDatabase);
    journal.sql("CREATE TRIGGER stop_case BEFORE UPDATE OF path ON local_locations BEGIN SELECT RAISE(ABORT,'case "
                "completion fault'); END;");
    rejected(
      [&] {
        store.relocate(id, caseSource, caseTarget);
      },
      "Case-only injected completion failure did not stop operation");
    check(reader::detail::libraryExactFileName(caseTarget) && store.hasPendingRelocation(),
          "Native case-only rename did not change spelling");
    journal.sql("DROP TRIGGER stop_case;");
  }
  LibraryStore caseRestarted(caseDatabase);
  check(caseRestarted.findByPath(caseTarget)->id == id && !caseRestarted.hasPendingRelocation(),
        "Case-only move did not recover");
#endif
  const auto otherRoot = otherVolumeRoot();
  if (!otherRoot.empty()) {
    Fixtures fixture;
    fixture.book("source.fb2");
    const auto source = std::filesystem::canonical(fixture.path / "books/source.fb2");
    const auto permitted = std::filesystem::canonical(otherRoot);
    const auto outside = permitted / fixture.path.filename();
    check(outside.parent_path() == permitted, "Invalid cross-volume fixture location");
    std::filesystem::create_directory(outside);
    const auto marker = outside / "marker";
    std::ofstream(marker) << "owned marker";
    const auto sourceToken = *reader::detail::libraryFileIdentity(source);
    const auto markerToken = *reader::detail::libraryFileIdentity(marker);
    if (sourceToken.substr(0, sourceToken.find(':')) != markerToken.substr(0, markerToken.find(':'))) {
      LibraryStore store(fixture.path / "library.sqlite");
      store.scan(fixture.path / "books");
#ifdef _WIN32
      const auto contents = fileBytes(source);
      const auto stamp = std::filesystem::last_write_time(source);
      const auto bookId = store.findByPath(source)->id;
      store.relocate(bookId, source, outside / "moved.fb2");
      check(!std::filesystem::exists(source) && fileBytes(outside / "moved.fb2") == contents &&
              std::filesystem::last_write_time(outside / "moved.fb2") == stamp &&
              store.findByPath(outside / "moved.fb2")->id == bookId && !store.hasPendingRelocation(),
            "Cross-volume move lost bytes, timestamp or publication identity");
      std::cout << "Cross-volume copy verified\n";
#else
      rejected(
        [&] {
          store.relocate(store.findByPath(source)->id, source, outside / "moved.fb2");
        },
        "Unsupported identity-safe cross-volume cleanup was accepted");
#endif
    } else {
      std::cout << "Cross-volume rejection unverified: fixture has the same native volume\n";
    }
    check(outside.parent_path() == permitted, "Cross-volume cleanup escaped its owned directory");
    std::filesystem::remove_all(outside);
  } else {
    std::cout << "Cross-volume rejection unverified: no owned other-volume fixture supplied\n";
  }
}

#ifdef _WIN32
struct CopyFixtures {
  Fixtures local;
  std::filesystem::path permitted, outside, source, target, temporary, database;
  std::string contents;
  std::uint64_t id{};
  std::filesystem::file_time_type timestamp;

  explicit CopyFixtures(const std::filesystem::path &root, bool namedStream = false) {
    permitted = std::filesystem::canonical(root);
    outside = permitted / local.path.filename();
    check(outside.parent_path() == permitted, "Copy fixture escaped its owned volume root");
    check(std::filesystem::create_directory(outside), "Copy fixture directory already exists");
    source = local.path / "books" / "source.fb2";
    target = outside / "destination.fb2";
    temporary = outside / ".owned-copy.tmp";
    database = local.path / "copy.sqlite";
    constexpr std::size_t FIXTURE_BYTES = 3 * 64 * 1024 + 123;
    contents.resize(FIXTURE_BYTES);
    for (std::size_t index = 0; index < contents.size(); ++index)
      contents[index] = static_cast<char>(index % 251);
    std::ofstream(source, std::ios::binary).write(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (namedStream) {
      std::ofstream annotation(std::filesystem::path(source.native() + L":annotation"));
      annotation << "must survive";
      check(annotation.good(), "Cannot create owned ADS fixture before catalogue observation");
    }
    timestamp = std::filesystem::last_write_time(source);
    LibraryStore store(database);
    BookMetadata metadata;
    metadata.title = "Original binary copy fixture";
    metadata.format = "FB2";
    id = store.importAcquisition(source, metadata, {"opds", "copy-entry", "https://example.test/opds"});
  }

  ~CopyFixtures() {
    if (outside.parent_path() == permitted) {
      std::error_code error;
      std::filesystem::remove_all(outside, error);
    }
  }

  void duplicate(const std::filesystem::path &path, bool corrupt = false) const {
    auto bytes = contents;
    if (corrupt)
      bytes[bytes.size() / 2] ^= 1;
    std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    std::filesystem::last_write_time(path, timestamp);
  }
};

void crossVolumeCopyPhases() {
  const auto other = otherVolumeRoot();
  if (other.empty()) {
    std::cout << "Cross-volume phase fixtures not executed: no owned second-volume root\n";
    return;
  }
  {
    CopyFixtures fixture(other);
    const auto a = *reader::detail::libraryFileKey(fixture.source);
    std::ofstream(fixture.temporary) << "volume marker";
    const auto b = *reader::detail::libraryFileKey(fixture.temporary);
    std::filesystem::remove(fixture.temporary);
    if (a.substr(0, a.find(':')) == b.substr(0, b.find(':'))) {
      std::cout << "Cross-volume phase fixtures not executed: supplied root is on the same native volume\n";
      return;
    }
  }
  for (const bool cleanupFailure : {false, true}) {
    CopyFixtures fixture(other);
    {
      LibraryStore store(fixture.database);
      JournalDatabase journal(fixture.database);
      journal.sql(cleanupFailure ? "CREATE TRIGGER stop_copy BEFORE DELETE ON file_operations WHEN OLD.phase='CLEANUP' "
                                   "BEGIN SELECT RAISE(ABORT,'cleanup fault'); END;"
                                 : "CREATE TRIGGER stop_copy BEFORE UPDATE OF path ON local_locations BEGIN SELECT "
                                   "RAISE(ABORT,'catalogue fault'); END;");
      rejected(
        [&] {
          store.relocate(fixture.id, fixture.source, fixture.target);
        },
        "Copy phase fault did not stop completion");
      check(fileBytes(fixture.target) == fixture.contents && store.hasPendingRelocation(),
            "Validated copy or cleanup journal was lost");
      check(std::filesystem::exists(fixture.source) != cleanupFailure,
            "Source lifetime crossed the wrong catalogue phase");
      journal.sql("DROP TRIGGER stop_copy;");
    }
    if (cleanupFailure)
      std::ofstream(fixture.source) << "foreign replacement";
    LibraryStore restarted(fixture.database);
    check(restarted.findByPath(fixture.target)->id == fixture.id && !restarted.hasPendingRelocation() &&
            fileBytes(fixture.target) == fixture.contents &&
            std::filesystem::last_write_time(fixture.target) == fixture.timestamp,
          "Interrupted copy did not retain identity, bytes and timestamp");
    check(!cleanupFailure || fileBytes(fixture.source) == "foreign replacement",
          "Recovery deleted a replacement source");
    check(cleanupFailure || !std::filesystem::exists(fixture.source),
          "Recovery failed to retire the verified original");
    const auto acquisition = restarted.findAcquisition("https://example.test/opds", "copy-entry", "FB2");
    check(acquisition && acquisition->id == fixture.id && acquisition->positionAliases.size() == 1 &&
            acquisition->positionAliases.front() == fixture.source,
          "Cross-volume recovery lost OPDS provenance or the old position alias");
  }
  for (const unsigned scenario : {0U, 1U, 2U, 3U, 4U}) {
    CopyFixtures fixture(other);
    fixture.duplicate(fixture.target);
    {
      JournalDatabase journal(fixture.database);
      journal.copyState(fixture.id, fixture.source, fixture.target, fixture.temporary, "CLEANUP",
                        *reader::detail::libraryFileKey(fixture.target),
                        *reader::detail::libraryFileIdentity(fixture.target), true);
    }
    if (scenario == 0)
      std::filesystem::remove(fixture.target);
    if (scenario == 1)
      std::ofstream(fixture.target, std::ios::app) << "changed";
    if (scenario == 4)
      std::ofstream(fixture.source, std::ios::app) << "new source content";
    std::stop_source cancel;
    if (scenario == 2)
      cancel.request_stop();
    if (scenario == 3) {
      std::filesystem::rename(fixture.source, fixture.local.path / "original-backup.fb2");
      std::ofstream(fixture.source) << "foreign source";
      LibraryStore restarted(fixture.database);
      check(!restarted.hasPendingRelocation() && fileBytes(fixture.source) == "foreign source",
            "Cleanup recovery touched an unrelated source");
    } else {
      rejected(
        [&] {
          LibraryStore restarted(fixture.database, {}, cancel.get_token());
        },
        "Unsafe or cancelled copy cleanup was accepted");
      JournalDatabase journal(fixture.database);
      check(journal.count() == 1 &&
              fileBytes(fixture.source) == (scenario == 4 ? fixture.contents + "new source content" : fixture.contents),
            "Failed cleanup deleted the original or its journal");
      check(scenario != 4 || fileBytes(fixture.target) == fixture.contents,
            "Changed-original refusal modified the verified destination");
    }
  }
  for (const unsigned scenario : {0U, 1U, 2U, 3U}) {
    CopyFixtures fixture(other);
    fixture.duplicate(fixture.temporary, scenario == 0);
    const auto ownedKey = *reader::detail::libraryFileKey(fixture.temporary);
    const auto copyToken = *reader::detail::libraryFileIdentity(fixture.temporary);
    {
      JournalDatabase journal(fixture.database);
      journal.copyState(fixture.id, fixture.source, fixture.target, fixture.temporary,
                        scenario == 0   ? "VERIFIED"
                        : scenario == 1 ? "PREPARED"
                                        : "COPYING",
                        scenario == 1 ? "" : ownedKey, scenario == 0 ? copyToken : "");
    }
    if (scenario == 3) {
      std::filesystem::rename(fixture.temporary, fixture.outside / "owned-backup.tmp");
      std::ofstream(fixture.temporary) << "foreign temporary";
    }
    if (scenario == 2) {
      LibraryStore restarted(fixture.database);
      check(!restarted.hasPendingRelocation() && !std::filesystem::exists(fixture.temporary),
            "Owned partial copy was not safely aborted");
    } else {
      rejected(
        [&] {
          LibraryStore restarted(fixture.database);
        },
        "Wrong-content or unowned temporary copy was accepted");
      JournalDatabase journal(fixture.database);
      check(journal.count() == 1 && std::filesystem::exists(fixture.temporary),
            "Ambiguous temporary copy or journal was deleted");
    }
    check(fileBytes(fixture.source) == fixture.contents && !std::filesystem::exists(fixture.target),
          "Copy recovery damaged the original or published an unverified copy");
  }
  {
    CopyFixtures fixture(other);
    {
      reader::detail::LibraryFileMove original(fixture.source, fixture.target, true);
      auto partial = reader::detail::LibraryFileMove::createTemporary(fixture.temporary);
      check(original.copyChunkTo(*partial, {}), "Partial copy fixture did not write its first chunk");
      std::stop_source cancel;
      cancel.request_stop();
      rejected(
        [&] {
          original.copyTo(*partial, cancel.get_token());
        },
        "Cancelled copy continued");
      check(std::filesystem::file_size(fixture.temporary) > 0 &&
              std::filesystem::file_size(fixture.temporary) < fixture.contents.size(),
            "Cancellation fixture did not leave a bounded partial copy");
      partial->eraseOwned(partial->fileKey(), false);
    }
    check(fileBytes(fixture.source) == fixture.contents && !std::filesystem::exists(fixture.temporary),
          "Cancelled native copy damaged the source or retained its owned temporary");
  }
  {
    CopyFixtures fixture(other);
    std::stop_source cancel;
    cancel.request_stop();
    LibraryStore store(fixture.database);
    rejected(
      [&] {
        store.relocate(fixture.id, fixture.source, fixture.target, cancel.get_token());
      },
      "Already cancelled move was accepted");
    check(!store.hasPendingRelocation() && fileBytes(fixture.source) == fixture.contents &&
            !std::filesystem::exists(fixture.target),
          "Early cancellation changed files or retained a journal");
  }
  {
    CopyFixtures fixture(other, true);
    const auto stream = std::filesystem::path(fixture.source.native() + L":annotation");
    LibraryStore store(fixture.database);
    bool namedStreamRejected = false;
    try {
      store.relocate(fixture.id, fixture.source, fixture.target);
    } catch (const ReaderError &error) {
      namedStreamRejected = std::string_view(error.what()).find("named data streams") != std::string_view::npos;
    }
    check(namedStreamRejected, "Cross-volume ADS refusal did not report its data-preservation restriction");
    check(!store.hasPendingRelocation() && fileBytes(fixture.source) == fixture.contents &&
            fileBytes(stream) == "must survive" && !std::filesystem::exists(fixture.target),
          "Named-stream refusal damaged source data or published a partial copy");
  }
  std::cout << "Cross-volume phase, corruption, cancellation and ownership fixtures completed\n";
}
#endif

void identityAndSearch() {
  Fixtures fixture;

  fixture.book("a.fb2", "ЁЖИК");
  fixture.book("b.fb2", "ЁЖИК");

  const auto database = fixture.path / "db" / "library.sqlite";
  std::string identity;
  std::uint64_t id{};

  {
    LibraryStore store(database);

    identity = store.identity();
    check(store.scan(fixture.path / "books").complete, "Initial scan incomplete");

    auto page = store.query({});

    check(page.total == 2 && page.books.size() == 2, "Same metadata merged independent files");
    check(page.books[0].id != page.books[1].id, "Publication identity collision");
    check(page.books[0].sources.size() == 1 && page.books[0].sources[0].kind == "local", "Missing provenance");
    LibraryQuery search;

    search.text = "ёжик";
    check(store.query(search).total == 2, "Cyrillic/Yo title fold failed");
    search.text = "ёлена петрова";
    check(store.query(search).total == 2, "Cyrillic author fold failed");
    search.text = "123-45";
    check(store.query(search).total == 2, "Identifier search failed");
    search.text = "a.fb2";

    const auto exactPath = store.query(search);

    check(exactPath.total == 1 && exactPath.books.size() == 1 && exactPath.books[0].locations.size() == 1 &&
            exactPath.books[0].locations[0].path.filename() == "a.fb2",
          "Exact fixture path search failed");
    id = exactPath.books[0].id;
    std::cout << "Fixture identity: first equal-title ID=" << page.books[0].id << "; a.fb2 ID=" << id << '\n';
    search.text = "%' OR 1=1 --";
    check(store.query(search).total == 0, "Query interpreted SQL/wildcards");
    search = {};
    search.offset = 1;
    search.limit = 1;
    check(store.query(search).total == 2 && store.query(search).books.size() == 1, "Pagination broken");
    search.limit = 201;
    rejected(
      [&] {
        store.query(search);
      },
      "Unbounded page accepted");
    search = {};
    search.offset = 100001;
    rejected(
      [&] {
        store.query(search);
      },
      "Unbounded offset accepted");
    search = {};
    search.text.assign(513, 'a');
    rejected(
      [&] {
        store.query(search);
      },
      "Unbounded query accepted");
    search.text = std::string(1, static_cast<char>(0xff));
    rejected(
      [&] {
        store.query(search);
      },
      "Invalid UTF8 accepted");
    check(store.scan(fixture.path / "books").unchanged == 2, "Incremental scan reread unchanged metadata");
  }

  {
    LibraryStore store(database);

    LibraryQuery search;

    search.text = "a.fb2";

    const auto reopened = store.query(search);

    check(store.identity() == identity && reopened.total == 1 && reopened.books[0].id == id,
          "Reopen changed exact-path catalogue identity");
    fixture.book("a.fb2", "Changed title with distinct size");
    check(store.scan(fixture.path / "books").indexed == 1, "Changed metadata not refreshed");
    search.text = "changed title";
    check(store.query(search).books[0].id == id, "Changed file lost identity");
    std::filesystem::remove(fixture.path / "books/a.fb2");
    check(store.scan(fixture.path / "books").complete, "Removal scan incomplete");
    search.includeMissing = false;
    check(store.query(search).total == 0, "Disappeared file still available");
    search.includeMissing = true;
    check(store.query(search).books[0].id == id, "Missing record deleted");
    fixture.book("a.fb2", "Restored title");
    store.scan(fixture.path / "books");
    search.text = "restored";
    check(store.query(search).books[0].id == id, "Restored path received new identity");
    std::filesystem::rename(fixture.path / "books/a.fb2", fixture.path / "books/renamed.fb2");
    store.scan(fixture.path / "books");
    search.includeMissing = false;
    check(store.query(search).books[0].id != id && store.query({}).total == 3, "Rename incorrectly merged identity");
    std::filesystem::create_directory(fixture.path / "books/child");
    rejected(
      [&] {
        store.scan(fixture.path / "books/child");
      },
      "Overlapping root accepted");
    std::filesystem::rename(fixture.path / "books", fixture.path / "offline");
    check(!store.scan(fixture.path / "books").complete, "Offline root completed");
    search.text.clear();
    check(store.query(search).total == 2, "Offline root marked existing entries missing");
  }
}

void partialAndCallbacks() {
  Fixtures fixture;

  fixture.book("a.fb2");
  fixture.book("b.fb2");

  const auto database = fixture.path / "catalogue.sqlite";

  {
    LibraryStore store(database);

    store.scan(fixture.path / "books");
  }

  std::filesystem::remove(fixture.path / "books/b.fb2");

  {
    LibraryLimits limits;

    limits.maxFiles = 1;

    LibraryStore store(database, limits);

    std::ofstream(fixture.path / "books/junk.bin") << "junk";
    check(!store.scan(fixture.path / "books").complete, "Entry limited traversal completed");

    LibraryQuery query;

    query.includeMissing = false;
    check(store.query(query).total == 2, "Partial traversal marked unseen files missing");
  }

  {
    LibraryStore store(database);
    std::stop_source cancellation;

    cancellation.request_stop();
    check(store.scan(fixture.path / "books", cancellation.get_token()).cancelled, "Cancellation ignored");

    bool callbackThrew = false;

    try {
      store.scan(fixture.path / "books", {}, [](const auto &) {
        throw std::runtime_error("callback");
      });
    } catch (const std::runtime_error &) {
      callbackThrew = true;
    }

    check(callbackThrew, "Callback exception lost");
    check(store.scan(fixture.path / "books").complete, "Callback left connection in transaction");
    check(store.query({}).total == 2, "Callback failure destroyed records");
    bool reentryRejected = false;

    store.scan(fixture.path / "books", {}, [&](const auto &) {
      try {
        store.query({});
      } catch (const ReaderError &) {
        reentryRejected = true;
      }
    });
    check(reentryRejected, "Callback reentry allowed");
  }

  // Deliberately exceed a progress batch so cancellation observes committed records.
  for (int i = 0; i != 135; ++i) {
    fixture.book("batch" + std::to_string(i) + ".fb2");
  }

  {
    LibraryStore store(database);
    std::stop_source cancellation;

    const auto result = store.scan(fixture.path / "books", cancellation.get_token(), [&](const auto &progress) {
      if (progress.visited >= 128) {
        cancellation.request_stop();
      }
    });

    check(result.cancelled && !result.complete && result.indexed > 0, "Partial committed cancellation failed");
    check(store.query({}).total > 2, "Cancellation rolled back published progress");
    bool failedAfterCommit = false;

    try {
      store.scan(fixture.path / "books", {}, [](const auto &progress) {
        if (progress.visited >= 128) {
          throw std::runtime_error("committed progress");
        }
      });
    } catch (const std::runtime_error &) {
      failedAfterCommit = true;
    }

    check(failedAfterCommit && store.query({}).total > 2, "Committed callback failure lost data/connection");
    check(store.scan(fixture.path / "books").complete, "Resume after cancellation failed");
  }
}

void invalidAndTraversal() {
  Fixtures fixture;

  fixture.book("a.fb2");
  std::filesystem::create_directories(fixture.path / "books/deep/more");
  fixture.book("deep/more/b.fb2");

  {
    LibraryLimits limits;

    limits.maxDepth = 0;

    LibraryStore store(":memory:", limits);

    check(!store.scan(fixture.path / "books").complete, "Depth limit ignored");
    check(store.query({}).total == 1, "Depth limit followed nested directories");
  }

  {
    LibraryLimits limits;

    limits.maxEntries = 1;

    LibraryStore store(":memory:", limits);

    check(!store.scan(fixture.path / "books").complete && store.query({}).total == 1, "Publication cap ignored");
  }

  std::error_code symlinkError;

  std::filesystem::create_directory_symlink(fixture.path / "books", fixture.path / "books/loop", symlinkError);

  {
    LibraryStore store(":memory:");

    check(store.scan(fixture.path / "books").complete && store.query({}).total == 2, "Symlink traversal recursed");
  }

  const auto corrupt = fixture.path / "corrupt.sqlite";

  std::ofstream(corrupt, std::ios::binary) << "This is not SQLite";
  rejected(
    [&] {
      LibraryStore store(corrupt);
    },
    "Corrupt database overwritten");

  const auto unsupported = fixture.path / "unsupported.sqlite";
  sqlite3 *db = nullptr;

  check(sqlite3_open(unsupported.string().c_str(), &db) == SQLITE_OK, "Cannot prepare schema fixture");
  check(sqlite3_exec(db, "PRAGMA application_id=1380209228; PRAGMA user_version=999", nullptr, nullptr, nullptr) ==
          SQLITE_OK,
        "Cannot set schema fixture");
  sqlite3_close(db);
  rejected(
    [&] {
      LibraryStore store(unsupported);
    },
    "Future schema overwritten");

  const auto unrelated = fixture.path / "unrelated.sqlite";

  check(sqlite3_open(unrelated.string().c_str(), &db) == SQLITE_OK, "Cannot prepare unrelated fixture");
  check(sqlite3_exec(db, "CREATE TABLE unrelated(value)", nullptr, nullptr, nullptr) == SQLITE_OK,
        "Cannot create unrelated fixture");
  sqlite3_close(db);
  rejected(
    [&] {
      LibraryStore store(unrelated);
    },
    "Unrelated database overwritten");
}

void returnBounds() {
  Fixtures fixture;

  fixture.book("a.fb2");

  const auto database = fixture.path / "bounded.sqlite";

  {
    LibraryStore store(database);

    check(store.scan(fixture.path / "books").complete, "Cannot seed bounded database");
  }

  const auto modify = [&](const char *sql) {
    sqlite3 *db = nullptr;

    check(sqlite3_open(database.string().c_str(), &db) == SQLITE_OK, "Cannot reopen owned fixture");

    const auto code = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);

    sqlite3_close(db);
    check(code == SQLITE_OK, "Cannot mutate owned fixture");
  };

  modify("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<33) "
         "INSERT INTO authors SELECT 1,'extra' FROM n");

  {
    LibraryStore store(database);

    rejected(
      [&] {
        store.query({});
      },
      "Unbounded author child rows admitted");
  }

  modify("DELETE FROM authors; UPDATE publications SET title=replace(hex(zeroblob(4097)),'00','a')");

  {
    LibraryStore store(database);

    rejected(
      [&] {
        store.query({});
      },
      "Oversized database text copied into page");
  }

  modify("UPDATE publications SET title='valid'; "
         "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<17) "
         "INSERT INTO source_origins SELECT 1,'local','id','uri' FROM n");

  {
    LibraryStore store(database);

    rejected(
      [&] {
        store.query({});
      },
      "Unbounded provenance child rows admitted");
  }

  modify("DELETE FROM source_origins");

  {
    LibraryLimits limits;

    limits.maxPageBytes = 1;

    LibraryStore store(database, limits);

    rejected(
      [&] {
        store.query({});
      },
      "Aggregate page byte bound ignored");
  }

  std::filesystem::create_directory(fixture.path / "second");

  {
    LibraryLimits limits;

    limits.maxRoots = 1;

    LibraryStore store(database, limits);

    rejected(
      [&] {
        store.scan(fixture.path / "second");
      },
      "Root admission cap ignored");
    check(store.roots().size() == 1, "Rejected root changed registry");
  }

  modify("INSERT INTO roots(path) VALUES('owned-corrupt-extra-root')");

  {
    LibraryLimits limits;

    limits.maxRoots = 1;

    LibraryStore store(database, limits);

    rejected(
      [&] {
        store.roots();
      },
      "Root return cap ignored");
  }
}

void callbackPathnamesRoundTrip() {
  Fixtures fixture;
  const auto upperName = std::filesystem::path(u8"ВЕРХНИЙ_UpperCase.FB2");
  const auto lowerName = std::filesystem::path(u8"верхний_uppercase.fb2");

  fixture.book(upperName);

  const bool caseSensitive = !std::filesystem::exists(fixture.path / "books" / lowerName);

  if (caseSensitive) {
    fixture.book(lowerName);
  }

  const auto root = fixture.path / "UPPER_Root";

  std::filesystem::rename(fixture.path / "books", root);

  LibraryStore store(":memory:");
  std::size_t callbacks{};

  const auto result = store.scan(root, {}, [&](const auto &) {
    ++callbacks;
  });
  const auto page = store.query({});
  const auto expectedCount = caseSensitive ? 2U : 1U;
  bool exactUpperPath = false;

  check(result.complete && callbacks >= 2 && page.total == expectedCount, "Path round-trip scan/count failed");

  for (const auto &book : page.books) {
    check(book.locations.size() == 1, "Path round-trip lost location");

    const auto &path = book.locations[0].path;

    if (path.filename().native() == upperName.native()) {
      exactUpperPath = true;
    }

    std::ifstream opened(path, std::ios::binary);

    check(opened.good(), "Stored path cannot reopen the indexed file");
  }

  check(exactUpperPath, "Stored uppercase Cyrillic filename lost original spelling");
  check(store.roots().size() == 1 &&
          store.roots()[0].path.generic_u8string() == std::filesystem::weakly_canonical(root).generic_u8string(),
        "Stored root lost actual normalized spelling");

  if (caseSensitive) {
    check(page.books[0].id != page.books[1].id, "Distinct case-sensitive filenames were merged");
  }

  const auto repeated = store.scan(root);

  check(repeated.complete && repeated.unchanged == expectedCount && store.query({}).total == expectedCount,
        "Path round-trip repeat scan changed identities");
  std::cout << "Path round-trip: original uppercase filename/root preserved; case-sensitive=" << caseSensitive << '\n';
}

void scanLeaseAcrossStores() {
  Fixtures fixture;

  fixture.book("a.fb2");

  const auto database = fixture.path / "shared.sqlite";
  LibraryStore first(database);
  LibraryStore second(database);

  check(first.scan(fixture.path / "books").complete, "Cannot seed shared catalogue");
  fixture.book("b.fb2");

  bool callbackChecked = false;

  const auto result = first.scan(fixture.path / "books", {}, [&](const auto &) {
    if (callbackChecked) {
      return;
    }

    callbackChecked = true;
    check(second.query({}).total == 1, "WAL query blocked during another store's scan");

    bool busy = false;

    try {
      second.scan(fixture.path / "books");
    } catch (const ReaderError &failure) {
      busy = failure.code == ErrorCode::IO_ERROR && std::string(failure.what()).find("busy") != std::string::npos;
    }

    check(busy, "Concurrent store scan did not reject with busy diagnostic");
    check(second.query({}).total == 1, "Rejected scan changed catalogue observations");
  });

  check(callbackChecked && result.complete && second.query({}).total == 2, "Owning scan failed after contention");
  check(second.scan(fixture.path / "books").complete, "Scan lease was not released after return");

  auto sidecar = std::filesystem::weakly_canonical(database);

  sidecar += ".scan.lock";
  check(std::filesystem::is_regular_file(sidecar), "Persistent scan lock sidecar was removed");

  bool callbackThrew = false;

  try {
    first.scan(fixture.path / "books", {}, [](const auto &) {
      throw std::runtime_error("lease unwind");
    });
  } catch (const std::runtime_error &) {
    callbackThrew = true;
  }

  check(callbackThrew && second.scan(fixture.path / "books").complete, "Exceptional scan retained its lease");
  std::cout << "Scan lease: busy rejection, concurrent WAL query, normal/exceptional release passed\n";
}

void siblingRootCapacity() {
  Fixtures fixture;
  LibraryStore store(":memory:");
  constexpr std::size_t ROOT_COUNT = 64;
  const auto started = std::chrono::steady_clock::now();

  for (std::size_t index = 0; index < ROOT_COUNT; ++index) {
    const auto name = "sibling-" + std::to_string(index);
    const auto root = fixture.path / name;

    std::filesystem::create_directory(root);
    fixture.book(std::filesystem::path("..") / name / "book.fb2");

    const auto result = store.scan(root);

    check(result.complete && result.indexed == 1, "Sibling root did not complete normally");
  }

  for (std::size_t index = 0; index < ROOT_COUNT; ++index) {
    const auto result = store.scan(fixture.path / ("sibling-" + std::to_string(index)));

    check(result.complete && result.unchanged == 1, "Sibling root rescan did not preserve its publication");
  }

  check(store.roots().size() == ROOT_COUNT && store.query({}).total == ROOT_COUNT,
        "Sibling root capacity changed root/publication identities");

  const auto elapsed =
    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);

  std::cout << "Sibling roots: " << ROOT_COUNT << " initial + " << ROOT_COUNT << " repeat scans, " << elapsed.count()
            << " ms\n";
}

void aliasParentRootResolution() {
  Fixtures fixture;
  const auto physical = fixture.path / "physical";
  const auto lexical = fixture.path / "lexical";

  std::filesystem::create_directories(physical / "nested");
  std::filesystem::create_directories(physical / "books");
  std::filesystem::create_directories(lexical / "books");
  fixture.book("native.fb2", "Native parent selection");
  fixture.book("lexical.fb2", "Lexical parent selection");
  std::filesystem::rename(fixture.path / "books/native.fb2", physical / "books/native.fb2");
  std::filesystem::rename(fixture.path / "books/lexical.fb2", lexical / "books/lexical.fb2");

  std::error_code error;

  std::filesystem::create_directory_symlink(physical / "nested", lexical / "alias", error);

  if (error) {
    std::cout << "Alias-parent resolution regression skipped: directory symlink unavailable (" << error.value()
              << ")\n";

    return;
  }

  const auto supplied = lexical / "alias" / ".." / "books";
  const bool selectsNative = std::filesystem::is_regular_file(supplied / "native.fb2");
  const bool selectsLexical = std::filesystem::is_regular_file(supplied / "lexical.fb2");

  check(selectsNative != selectsLexical, "Alias-parent fixture did not select one distinct native directory");

  LibraryStore store(":memory:");

  check(store.scan(supplied).complete, "Alias-parent root scan did not complete");

  const auto page = store.query({});
  const auto expected = selectsNative ? "native.fb2" : "lexical.fb2";

  check(page.total == 1 && page.books.size() == 1 && page.books[0].locations.size() == 1 &&
          page.books[0].locations[0].path.filename() == expected,
        "Alias-parent scan changed the directory selected by the native supplied path");
  check(store.roots().size() == 1 && std::filesystem::equivalent(store.roots()[0].path, supplied),
        "Alias-parent scan registered a different physical root");
  std::cout << "Alias-parent resolution: native supplied path selected " << expected << "; matching root indexed\n";
}

void unresolvedRootOverlap() {
  Fixtures fixture;
  const auto physical = fixture.path / "physical";
  const auto database = fixture.path / "unresolved.sqlite";

  std::filesystem::create_directories(physical / "nested");

  {
    LibraryStore store(database);

    check(store.scan(physical).complete, "Cannot seed unresolved-root fixture");
  }

  const auto markUnresolved = [&](const std::filesystem::path &path) {
    sqlite3 *db = nullptr;
    sqlite3_stmt *update = nullptr;
    const auto text = path.generic_u8string();

    check(sqlite3_open(database.string().c_str(), &db) == SQLITE_OK, "Cannot open unresolved-root fixture");

    auto code = sqlite3_prepare_v2(db, "UPDATE roots SET path=?,resolved=0", -1, &update, nullptr);

    if (code == SQLITE_OK) {
      code = sqlite3_bind_text(update, 1, reinterpret_cast<const char *>(text.data()), static_cast<int>(text.size()),
                               SQLITE_TRANSIENT);
    }

    if (code == SQLITE_OK) {
      code = sqlite3_step(update);
    }

    sqlite3_finalize(update);
    sqlite3_close(db);
    check(code == SQLITE_DONE, "Cannot mark owned fixture root unresolved");
  };

  markUnresolved(physical);

  {
    LibraryStore store(database);

    rejected(
      [&] {
        store.scan(physical / "nested");
      },
      "Unresolved root allowed an overlapping descendant");
    check(store.roots().size() == 1, "Rejected unresolved descendant changed root registry");
  }

#ifdef _WIN32
  const auto alias = fixture.path / "physical-alias";
  std::error_code error;

  std::filesystem::create_directory_symlink(physical, alias, error);

  if (error) {
    std::cout << "Unresolved physical-alias regression skipped: directory symlink unavailable (" << error.value()
              << ")\n";

    return;
  }

  // Model the spelling retained by permission fallback, rather than canonicalizing the
  // alias during registration. Only owned test data is edited; no ACL changes are needed.
  markUnresolved(alias);

  {
    LibraryStore store(database);

    rejected(
      [&] {
        store.scan(physical / "nested");
      },
      "Unresolved alias bypassed physical ancestor check");
    rejected(
      [&] {
        store.scan(physical);
      },
      "Unresolved alias bypassed physical equivalent-root check");
    check(store.roots().size() == 1, "Rejected unresolved alias changed root registry");
  }

  std::cout << "Unresolved roots: physical alias and ancestor rejection passed\n";
#else
  std::cout << "Unresolved roots: ancestor rejection passed\n";
#endif
}

#ifdef _WIN32
void windowsCaseAliasRoots() {
  Fixtures fixture;
  const auto upper = fixture.path / std::filesystem::path(u8"ΚΑΤΑΛΟΓΟΣ");
  const auto lower = fixture.path / std::filesystem::path(u8"καταλογοσ");

  std::filesystem::create_directories(upper / "nested");

  std::error_code error;

  if (!std::filesystem::equivalent(upper, lower, error)) {
    std::cout << "Greek root alias regression skipped: temporary directory uses case-sensitive paths\n";

    return;
  }

  fixture.book("greek.fb2", "Greek root identity fixture");
  std::filesystem::rename(fixture.path / "books/greek.fb2", upper / "greek.fb2");

  {
    LibraryStore store(":memory:");

    check(store.scan(upper).complete, "Cannot seed Windows Greek root");

    const auto original = store.query({});

    check(original.total == 1, "Greek fixture was not indexed");

    const auto publication = original.books[0].id;
    bool aliasRejected = false;

    try {
      const auto repeated = store.scan(lower);

      check(repeated.complete && repeated.unchanged == 1 && repeated.indexed == 0,
            "Accepted exact alias was not an unchanged scan of the same root");
    } catch (const ReaderError &) {
      aliasRejected = true;
    }

    const auto afterAlias = store.query({});

    check(store.roots().size() == 1 && afterAlias.total == 1 && afterAlias.books[0].id == publication,
          "Greek exact alias changed root/publication identity");
    std::cout << "Greek exact alias: canonical paths equal="
              << (std::filesystem::weakly_canonical(upper) == std::filesystem::weakly_canonical(lower))
              << "; rejected=" << aliasRejected << '\n';
    rejected(
      [&] {
        store.scan(lower / "nested");
      },
      "Greek alias descendant bypassed overlap check");
    check(store.roots().size() == 1, "Rejected case alias changed root registry");
  }

  {
    LibraryStore store(":memory:");

    check(store.scan(upper / "nested").complete, "Cannot seed Windows Greek nested root");
    rejected(
      [&] {
        store.scan(lower);
      },
      "Greek alias ancestor bypassed overlap check");
    check(store.roots().size() == 1, "Rejected ancestor alias changed root registry");
  }
}
#endif

std::string fixtureBytes(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);

  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void mutateDatabase(const std::filesystem::path &path, const char *sql) {
  sqlite3 *database = nullptr;
  const auto name = path.u8string();

  check(sqlite3_open(reinterpret_cast<const char *>(name.c_str()), &database) == SQLITE_OK,
        "Cannot open owned SQL fixture");

  const auto code = sqlite3_exec(database, sql, nullptr, nullptr, nullptr);

  sqlite3_close(database);
  check(code == SQLITE_OK, "Cannot mutate owned SQL fixture");
}

void createVersionOne(const std::filesystem::path &database, const std::filesystem::path &book) {
  // This is the shipped RDR-64 schema, independently of the current fresh-schema producer.
  mutateDatabase(
    database,
    "CREATE TABLE catalogue(identity TEXT NOT NULL);"
    "INSERT INTO catalogue VALUES('0123456789abcdef0123456789abcdef');"
    "CREATE TABLE roots(path TEXT PRIMARY KEY,complete INTEGER NOT NULL DEFAULT 0,diagnostic TEXT NOT NULL DEFAULT '',"
    "generation INTEGER NOT NULL DEFAULT 0,resolved INTEGER NOT NULL DEFAULT 1);"
    "CREATE TABLE publications(id INTEGER PRIMARY KEY AUTOINCREMENT,title TEXT NOT NULL DEFAULT '',"
    "series TEXT NOT NULL DEFAULT '',volume TEXT NOT NULL DEFAULT '',language TEXT NOT NULL DEFAULT '',"
    "format TEXT NOT NULL DEFAULT '',embedded INTEGER NOT NULL DEFAULT 0,diagnostic TEXT NOT NULL DEFAULT '',"
    "search TEXT NOT NULL DEFAULT '',title_sort TEXT NOT NULL DEFAULT '',author_sort TEXT NOT NULL DEFAULT '',"
    "format_sort TEXT NOT NULL DEFAULT '');"
    "CREATE INDEX publication_title ON publications(title_sort,id);"
    "CREATE INDEX publication_author ON publications(author_sort,id);"
    "CREATE INDEX publication_format ON publications(format_sort,id);"
    "CREATE TABLE authors(publication INTEGER NOT NULL REFERENCES publications(id),name TEXT NOT NULL);"
    "CREATE INDEX author_publication ON authors(publication);"
    "CREATE TABLE identifiers(publication INTEGER NOT NULL REFERENCES publications(id),scheme TEXT NOT NULL,value TEXT "
    "NOT NULL);"
    "CREATE INDEX identifier_publication ON identifiers(publication);"
    "CREATE TABLE local_locations(path TEXT PRIMARY KEY,publication INTEGER NOT NULL UNIQUE REFERENCES "
    "publications(id),"
    "root TEXT NOT NULL REFERENCES roots(path),available INTEGER NOT NULL,size INTEGER NOT NULL,modified INTEGER NOT "
    "NULL,"
    "seen INTEGER NOT NULL,retry INTEGER NOT NULL DEFAULT 0);"
    "CREATE INDEX location_root ON local_locations(root,seen);"
    "CREATE TABLE source_origins(publication INTEGER NOT NULL REFERENCES publications(id),kind TEXT NOT NULL,id TEXT "
    "NOT NULL,uri TEXT NOT NULL);"
    "CREATE INDEX origin_publication ON source_origins(publication);"
    "INSERT INTO publications(id,title,format,embedded,search,title_sort,author_sort,format_sort) "
    "VALUES(41,'Legacy title','FB2',1,'legacy title','legacy title','legacy author','fb2');"
    "INSERT INTO authors VALUES(41,'Legacy Author');"
    "INSERT INTO identifiers VALUES(41,'ISBN','same-isbn');"
    "PRAGMA application_id=1380209228; PRAGMA user_version=1;");

  sqlite3 *db = nullptr;
  const auto name = database.u8string();

  check(sqlite3_open(reinterpret_cast<const char *>(name.c_str()), &db) == SQLITE_OK, "Cannot seed version-one paths");

  const auto root = std::filesystem::canonical(book.parent_path()).generic_u8string();
  const auto path = std::filesystem::canonical(book).generic_u8string();
  sqlite3_stmt *statement = nullptr;
  auto code =
    sqlite3_prepare_v2(db, "INSERT INTO roots(path,complete,generation) VALUES(?,1,1)", -1, &statement, nullptr);

  if (code == SQLITE_OK) {
    code = sqlite3_bind_text(statement, 1, reinterpret_cast<const char *>(root.data()), static_cast<int>(root.size()),
                             SQLITE_TRANSIENT);
  }

  if (code == SQLITE_OK) {
    code = sqlite3_step(statement);
  }

  sqlite3_finalize(statement);
  check(code == SQLITE_DONE, "Cannot seed version-one root");
  statement = nullptr;
  code = sqlite3_prepare_v2(db, "INSERT INTO local_locations VALUES(?,41,?,1,?,?,1,0)", -1, &statement, nullptr);

  if (code == SQLITE_OK) {
    code = sqlite3_bind_text(statement, 1, reinterpret_cast<const char *>(path.data()), static_cast<int>(path.size()),
                             SQLITE_TRANSIENT);
  }

  if (code == SQLITE_OK) {
    code = sqlite3_bind_text(statement, 2, reinterpret_cast<const char *>(root.data()), static_cast<int>(root.size()),
                             SQLITE_TRANSIENT);
  }

  if (code == SQLITE_OK) {
    code = sqlite3_bind_int64(statement, 3, static_cast<sqlite3_int64>(std::filesystem::file_size(book)));
  }

  if (code == SQLITE_OK) {
    code = sqlite3_bind_int64(statement, 4, std::filesystem::last_write_time(book).time_since_epoch().count());
  }

  if (code == SQLITE_OK) {
    code = sqlite3_step(statement);
  }

  sqlite3_finalize(statement);
  sqlite3_close(db);
  check(code == SQLITE_DONE, "Cannot seed version-one location");
}

BookMetadata acquisitionMetadata() {
  BookMetadata metadata;

  metadata.title = "Provider title";
  metadata.authors.push_back("Provider Author");
  metadata.language = "en";
  metadata.format = "FB2";
  metadata.identifiers.push_back({"ISBN", "same-isbn"});
  metadata.embedded = true;

  return metadata;
}

void opdsMigrationAndIdentity() {
  Fixtures fixture;

  fixture.book("legacy.fb2", "Legacy native title");
  fixture.book("opaque-001.fb2", "Different native title");

  const auto database = fixture.path / "v1.sqlite";
  const auto acquired = fixture.path / "books" / "opaque-001.fb2";
  const auto before = fixtureBytes(acquired);

  createVersionOne(database, fixture.path / "books" / "legacy.fb2");

  std::uint64_t acquiredId{};

  {
    LibraryStore store(database);

    check(store.identity() == "0123456789abcdef0123456789abcdef", "Migration changed catalogue UUID");

    const auto legacy = store.query({});

    check(legacy.total == 1 && legacy.books[0].id == 41 && legacy.books[0].metadata.title == "Legacy title" &&
            legacy.books[0].metadata.authors[0] == "Legacy Author" && legacy.books[0].locations[0].available &&
            store.roots().size() == 1,
          "Migration lost legacy rows, identity or root observations");
    check(store.catalogues().empty(), "Migration invented saved catalogues");

    auto metadata = acquisitionMetadata();
    LibrarySource source{"opds",
                         "urn:entry:one",
                         "https://provider.test/opds",
                         "https://provider.test/book/one.fb2",
                         "application/x-fictionbook+xml",
                         "https://provider.test/cover/one.jpg"};

    acquiredId = store.importAcquisition(acquired, metadata, source);
    check(acquiredId > 41, "Migration reset publication sequence");

    const auto cached = store.findAcquisition(source.uri, source.id, metadata.format);

    check(cached && cached->id == acquiredId && cached->metadata.title == metadata.title &&
            cached->metadata.authors == metadata.authors && cached->locations.size() == 1 &&
            cached->sources.size() == 2 && cached->sources[1].kind == "opds" &&
            cached->sources[1].acquisitionUri == source.acquisitionUri &&
            cached->sources[1].mediaType == source.mediaType && cached->sources[1].coverUri == source.coverUri &&
            cached->sources[0].acquisitionUri.empty() && cached->sources[0].mediaType.empty() &&
            cached->sources[0].coverUri.empty(),
          "Acquisition lost provider metadata, local location or optional provenance");

    const auto page = store.query({.text = metadata.title});

    check(page.total == 1 && page.books[0].sources[1].acquisitionUri == source.acquisitionUri &&
            page.books[0].sources[1].mediaType == source.mediaType &&
            page.books[0].sources[1].coverUri == source.coverUri && page.books[0].sources[0].acquisitionUri.empty() &&
            page.books[0].sources[0].coverUri.empty(),
          "Normal catalogue query lost optional OPDS provenance or leaked it into a local source");
    check(store.roots().size() == 1, "Acquisition registered a synthetic scan root");
    check(store.importAcquisition(acquired, metadata, source) == acquiredId && store.query({}).total == 2,
          "Repeat acquisition lost provider identity");

    auto invalidSource = source;

    invalidSource.coverUri = "file:///cover.jpg";
    rejected(
      [&] {
        store.importAcquisition(acquired, metadata, invalidSource);
      },
      "Non-HTTP cover URL admitted");
    invalidSource = source;
    invalidSource.acquisitionUri = "https://user:password@provider.test/book";
    rejected(
      [&] {
        store.importAcquisition(acquired, metadata, invalidSource);
      },
      "Credential acquisition URL admitted");
    invalidSource = source;
    invalidSource.coverUri = "https://provider.test/" + std::string(8192, 'x');
    rejected(
      [&] {
        store.importAcquisition(acquired, metadata, invalidSource);
      },
      "Unbounded cover URL admitted");
    invalidSource = source;
    invalidSource.mediaType = "text/plain\nX-Header: value";
    rejected(
      [&] {
        store.importAcquisition(acquired, metadata, invalidSource);
      },
      "MIME controls admitted");
    invalidSource.mediaType = std::string(257, 'x');
    rejected(
      [&] {
        store.importAcquisition(acquired, metadata, invalidSource);
      },
      "Unbounded MIME type admitted");
    invalidSource.mediaType = std::string("\xc3\xa9", 2);
    rejected(
      [&] {
        store.importAcquisition(acquired, metadata, invalidSource);
      },
      "Non-ASCII MIME type admitted");
    check(store.findAcquisition(source.uri, source.id, metadata.format)->sources[1].coverUri == source.coverUri,
          "Rejected optional provenance update changed committed fields");

    source.coverUri = "https://provider.test/cover/updated.jpg";
    source.mediaType = "application/x-fictionbook+xml; charset=utf-8";
    check(store.importAcquisition(acquired, metadata, source) == acquiredId &&
            store.findAcquisition(source.uri, source.id, metadata.format)->sources[1].coverUri == source.coverUri,
          "Repeated import did not update optional provenance");
  }

  {
    LibraryStore reopened(database);
    const auto cached = reopened.findAcquisition("https://provider.test/opds", "urn:entry:one", "FB2");

    check(cached && cached->id == acquiredId && reopened.query({}).total == 2 &&
            cached->sources[1].acquisitionUri == "https://provider.test/book/one.fb2" &&
            cached->sources[1].mediaType == "application/x-fictionbook+xml; charset=utf-8" &&
            cached->sources[1].coverUri == "https://provider.test/cover/updated.jpg" &&
            cached->sources[0].mediaType.empty(),
          "Migration/acquisition identity or optional provenance did not survive reopen");
  }

  check(fixtureBytes(acquired) == before, "Import wrote acquisition bytes");

  // DDL failure occurs after the location rebuild starts; the whole migration must roll back.
  const auto rejectedDatabase = fixture.path / "blocked-v1.sqlite";

  createVersionOne(rejectedDatabase, fixture.path / "books" / "legacy.fb2");
  mutateDatabase(rejectedDatabase, "CREATE VIEW opds_acquisitions AS SELECT 1 AS publication");
  rejected(
    [&] {
      LibraryStore blocked(rejectedDatabase);
    },
    "Broken migration unexpectedly succeeded");
  mutateDatabase(
    rejectedDatabase,
    "DROP VIEW opds_acquisitions;"
    "CREATE TRIGGER assert_v1 BEFORE INSERT ON publications WHEN (SELECT user_version FROM pragma_user_version)!=1 "
    "BEGIN SELECT RAISE(ABORT,'migration changed version'); END;"
    "INSERT INTO publications(title) VALUES('after rejected migration'); DROP TRIGGER assert_v1;");

  LibraryStore recovered(rejectedDatabase);

  check(recovered.query({}).total == 2 && recovered.query({}).books[1].id == 41,
        "Failed migration damaged legacy schema/data");
  std::cout << "OPDS migration: v1 UUID/IDs/data preserved, rollback and reopen passed\n";
}

void opdsCataloguesAndLimits() {
  Fixtures fixture;
  LibraryLimits limits;

  limits.maxCatalogues = 2;

  LibraryStore store(fixture.path / "saved.sqlite", limits);
  const auto first = store.saveCatalogue("https://one.test/opds", "First");

  check(first != 0 && store.saveCatalogue("https://one.test/opds", "Renamed") == first,
        "Saved catalogue URL lost identity");
  check(store.saveCatalogue("http://two.test/opds?lang=ru", "Second") != first && store.catalogues().size() == 2 &&
          store.catalogues()[0].title == "Renamed",
        "Saved catalogues lost order/title or URL identity");
  rejected(
    [&] {
      store.saveCatalogue("https://three.test/opds", "Third");
    },
    "Saved catalogue limit ignored");
  rejected(
    [&] {
      store.saveCatalogue("file:///book", "Wrong scheme");
    },
    "Saved non-HTTP catalogue admitted");
  rejected(
    [&] {
      store.saveCatalogue("https://user:password@one.test/opds", "Secret");
    },
    "Credential URL admitted");
  rejected(
    [&] {
      store.saveCatalogue("https://one.test/\n", "Controls");
    },
    "URL controls admitted");
  rejected(
    [&] {
      store.saveCatalogue("https://one.test/opds", std::string(4097, 'x'));
    },
    "Unbounded title admitted");

  LibraryLimits smaller;

  smaller.maxCatalogues = 1;
  rejected(
    [&] {
      LibraryStore bounded(fixture.path / "saved.sqlite", smaller);
    },
    "Reopen ignored catalogue limit");
  check(store.catalogues().size() == 2, "Rejected saved-catalogue mutation changed records");
}

void opdsCatalogueManagement() {
  Fixtures fixture;

  fixture.book("downloaded.fb2");

  const auto path = fixture.path / "management.sqlite";
  const auto bookPath = fixture.path / "books" / "downloaded.fb2";
  const auto metadata = acquisitionMetadata();
  const LibrarySource source{"opds", "entry", "https://one.test/opds"};
  std::uint64_t first{};
  std::uint64_t second{};

  {
    LibraryStore store(path);

    first = store.saveCatalogue(source.uri, "One");
    second = store.saveCatalogue("https://two.test/opds", "Two");
    const auto book = store.importAcquisition(bookPath, metadata, source);

    check(store.updateCatalogue(first, "https://new.test/opds", "Книги") && store.catalogues()[0].id == first &&
            store.catalogues()[0].title == "Книги",
          "Catalogue update lost identity or UTF-8 title");
    rejected(
      [&] {
        store.updateCatalogue(first, "https://two.test/opds", "Collision");
      },
      "Duplicate catalogue URL admitted");
    check(store.catalogues()[0].url == "https://new.test/opds" && store.catalogues()[0].title == "Книги" &&
            store.catalogues()[1].title == "Two",
          "Duplicate update changed catalogues");
    check(!store.updateCatalogue(second + 100, "https://missing.test/opds", "Missing") &&
            !store.removeCatalogue(second + 100),
          "Unknown catalogue ID was reported present");
    for (const auto invalid : {std::uint64_t{0}, std::numeric_limits<std::uint64_t>::max()}) {
      rejected(
        [&] {
          store.updateCatalogue(invalid, source.uri, "Invalid");
        },
        "Invalid update ID admitted");
      rejected(
        [&] {
          store.removeCatalogue(invalid);
        },
        "Invalid delete ID admitted");
    }
    rejected(
      [&] {
        store.updateCatalogue(first, "file:///bad", "Invalid");
      },
      "Invalid updated URL admitted");
    rejected(
      [&] {
        store.updateCatalogue(first, source.uri, std::string(4097, 'x'));
      },
      "Unbounded updated title admitted");
    check(store.removeCatalogue(first) && !store.removeCatalogue(first), "Catalogue removal failed");
    const auto retained = store.findAcquisition(source.uri, source.id, metadata.format);

    check(retained && retained->id == book && std::filesystem::exists(bookPath),
          "Bookmark removal changed a downloaded book or its provenance");
    check(store.saveCatalogue(source.uri, "Again") > second, "Deleted catalogue ID was reused");
  }

  LibraryStore reopened(path);

  check(reopened.catalogues().size() == 2 && reopened.catalogues()[0].id == second &&
          reopened.findAcquisition(source.uri, source.id, metadata.format).has_value(),
        "Catalogue management or provenance did not survive reopen");
}

void opdsAcquisitionSeparationAndRollback() {
  Fixtures fixture;

  fixture.book("one.fb2");
  fixture.book("two.fb2");
  fixture.book("three.fb2");
  fixture.book("four.fb2");

  const auto firstPath = fixture.path / "books" / "one.fb2";
  const auto secondPath = fixture.path / "books" / "two.fb2";
  const auto thirdPath = fixture.path / "books" / "three.fb2";
  const auto database = fixture.path / "acquired.sqlite";
  auto metadata = acquisitionMetadata();
  LibrarySource firstSource{"opds", "same-entry", "https://one.test/opds"};
  LibraryStore store(database);
  const auto first = store.importAcquisition(firstPath, metadata, firstSource);

  rejected(
    [&] {
      store.importAcquisition(firstPath, metadata, {"opds", "other-entry", firstSource.uri});
    },
    "A different acquisition took an occupied path");
  check(store.query({}).total == 1, "Failed occupied-path import added a record");

  const auto second = store.importAcquisition(secondPath, metadata, {"opds", firstSource.id, "https://two.test/opds"});

  metadata.format = "PDF";

  const auto third = store.importAcquisition(thirdPath, metadata, firstSource);

  check(first != second && first != third && second != third && store.query({}).total == 3,
        "Provider/format boundaries merged equal title or ISBN");
  check(!store.findAcquisition(firstSource.uri, "not-there", "FB2"), "Unknown acquisition returned a publication");

  metadata.format = "FB2";
  metadata.title = "Updated provider title";

  check(store.importAcquisition(fixture.path / "books" / "four.fb2", metadata, firstSource) == first &&
          store.findAcquisition(firstSource.uri, firstSource.id, "FB2")->metadata.title == "Updated provider title",
        "Exact acquisition refresh lost ID or provider metadata");
  LibraryQuery downloaded;
  downloaded.downloadedOnly = true;
  downloaded.limit = 2;
  check(store.query(downloaded).total == 3 && store.query(downloaded).books.size() == 2,
        "Downloaded pagination lost acquisition records");
  downloaded.offset = 2;
  check(store.query(downloaded).books.size() == 1, "Downloaded pagination omitted the final record");
  downloaded.offset = 0;
  downloaded.text = "Updated provider title";
  check(store.query(downloaded).total == 1, "Downloaded search did not filter acquisitions");
  downloaded.text.clear();
  {
    LibraryStore reopened(database);
    check(reopened.query(downloaded).total == 3, "Downloaded records did not survive reopening");
  }
  check(store.roots().empty(), "Imports implicitly scanned/registered a folder");
  check(store.scan(fixture.path / "books").complete, "Cannot explicitly observe acquired files");

  check(store.query(downloaded).total == 3, "Scanned non-acquisitions leaked into downloads");

  std::filesystem::remove(fixture.path / "books" / "four.fb2");
  check(store.scan(fixture.path / "books").complete &&
          !store.findAcquisition(firstSource.uri, firstSource.id, "FB2")->locations[0].available,
        "Explicit-root scan failed to mark unseen acquisition missing");

  const auto failing = fixture.path / "failure.sqlite";

  {
    LibraryStore seed(failing);
  }

  mutateDatabase(failing, "CREATE TRIGGER reject_opds BEFORE INSERT ON source_origins WHEN NEW.kind='opds' "
                          "BEGIN SELECT RAISE(ABORT,'injected registration failure'); END;");
  LibraryStore blocked(failing);

  rejected(
    [&] {
      blocked.importAcquisition(firstPath, acquisitionMetadata(), firstSource);
    },
    "Injected import failure was not propagated");
  check(blocked.query({}).total == 0 && !blocked.findAcquisition(firstSource.uri, firstSource.id, "FB2"),
        "Failed import leaked publication, location or acquisition identity");
}

void opdsRetentionAndLease() {
  Fixtures fixture;

  fixture.book("one.fb2");
  fixture.book("two.fb2");

  const auto firstPath = fixture.path / "books" / "one.fb2";
  const auto secondPath = fixture.path / "books" / "two.fb2";
  const auto before = fixtureBytes(firstPath);
  auto metadata = acquisitionMetadata();
  LibrarySource source{"opds", "one", "https://provider.test/opds"};
  LibraryLimits countLimits;

  countLimits.maxAcquisitions = 1;

  LibraryStore countStore(":memory:", countLimits);
  const auto id = countStore.importAcquisition(firstPath, metadata, source);

  check(countStore.importAcquisition(firstPath, metadata, source) == id, "Same acquisition consumed a count slot");
  rejected(
    [&] {
      countStore.importAcquisition(secondPath, metadata, {"opds", "two", source.uri});
    },
    "Acquisition count retention limit ignored");
  check(countStore.query({}).total == 1 && fixtureBytes(firstPath) == before,
        "Retention rejection evicted a record or wrote a file");

  LibraryLimits byteLimits;

  byteLimits.maxAcquisitionTotalBytes = 2 * std::filesystem::file_size(firstPath) - 1;

  LibraryStore byteStore(":memory:", byteLimits);

  byteStore.importAcquisition(firstPath, metadata, source);
  rejected(
    [&] {
      byteStore.importAcquisition(secondPath, metadata, {"opds", "two", source.uri});
    },
    "Acquisition byte retention limit ignored");
  check(byteStore.importAcquisition(secondPath, metadata, source) == 1 && byteStore.query({}).total == 1,
        "Exact acquisition failed to subtract its previous retained bytes");

  LibraryLimits fileLimits;

  fileLimits.maxAcquisitionBytes = 1;

  LibraryStore fileStore(":memory:", fileLimits);

  rejected(
    [&] {
      fileStore.importAcquisition(firstPath, metadata, source);
    },
    "Oversize acquired file admitted");
  metadata.title.assign(4097, 'x');
  rejected(
    [&] {
      countStore.importAcquisition(firstPath, metadata, source);
    },
    "Unbounded acquisition title admitted");
  metadata = acquisitionMetadata();
  metadata.authors.assign(33, "Author");
  rejected(
    [&] {
      countStore.importAcquisition(firstPath, metadata, source);
    },
    "Unbounded acquisition authors admitted");
  metadata = acquisitionMetadata();
  metadata.authors.assign(32, std::string(4096, 'x'));
  rejected(
    [&] {
      countStore.importAcquisition(firstPath, metadata, source);
    },
    "Acquisition aggregate retained text limit ignored");
  metadata = acquisitionMetadata();
  metadata.title = std::string("\xc3\x28", 2);
  rejected(
    [&] {
      countStore.importAcquisition(firstPath, metadata, source);
    },
    "Invalid UTF-8 acquisition text admitted");
  metadata = acquisitionMetadata();

  const auto retainedDatabase = fixture.path / "retained.sqlite";

  {
    LibraryStore retained(retainedDatabase);

    retained.importAcquisition(firstPath, metadata, source);
    retained.importAcquisition(secondPath, metadata, {"opds", "two", source.uri});
  }

  rejected(
    [&] {
      LibraryStore lowered(retainedDatabase, countLimits);
    },
    "Reopen ignored acquisition count retention");
  rejected(
    [&] {
      LibraryStore lowered(retainedDatabase, byteLimits);
    },
    "Reopen ignored acquisition byte retention");

  const auto sharedDatabase = fixture.path / "shared-opds.sqlite";
  LibraryStore scanning(sharedDatabase);
  LibraryStore importing(sharedDatabase);
  bool observed = false;

  check(scanning
            .scan(fixture.path / "books", {},
                  [&](const LibraryScanProgress &) {
                    if (!observed) {
                      observed = true;
                      rejected(
                        [&] {
                          importing.importAcquisition(firstPath, metadata, source);
                        },
                        "Import bypassed another session's scan lease");
                      rejected(
                        [&] {
                          importing.saveCatalogue(source.uri, "While scanning");
                        },
                        "Saved catalogue bypassed mutation lease");
                      rejected(
                        [&] {
                          importing.updateCatalogue(1, source.uri, "Busy");
                        },
                        "Catalogue update bypassed mutation lease");
                      rejected(
                        [&] {
                          importing.removeCatalogue(1);
                        },
                        "Catalogue removal bypassed mutation lease");
                    }
                  })
            .complete &&
          observed,
        "Cannot exercise scan/import lease contention");
  check(importing.catalogues().empty(), "Busy catalogue save changed state");
  std::cout << "OPDS acquisition: retention deltas, no eviction, rollback and scan lease passed\n";
}

void opdsSharedMemoryCatalogue() {
  Fixtures fixture;

  fixture.book("one.fb2");

  const auto downloaded = fixture.path / "downloaded.fb2";

  std::filesystem::copy_file(fixture.path / "books" / "one.fb2", downloaded);

  const auto token = fixture.path.filename().string();
  const auto name = ":memory:" + token;
  std::string firstIdentity;

  {
    LibraryStore first(name);
    LibraryStore second(name);
    LibraryStore other(name + "-other");
    LibraryStore isolated(":memory:");

    firstIdentity = first.identity();
    check(firstIdentity == second.identity() && firstIdentity != other.identity() &&
            firstIdentity != isolated.identity(),
          "Named in-memory catalogue failed sharing or name isolation");

    const auto saved = first.saveCatalogue("https://memory.test/opds", "In memory");

    check(second.catalogues().size() == 1 && second.catalogues()[0].id == saved && other.catalogues().empty() &&
            isolated.catalogues().empty(),
          "Named in-memory saved catalogue was not visible to the second service");

    auto metadata = acquisitionMetadata();
    LibrarySource source{"opds", "memory-entry", "https://memory.test/opds"};
    bool contended = false;

    check(first
              .scan(fixture.path / "books", {},
                    [&](const LibraryScanProgress &) {
                      if (!contended) {
                        contended = true;
                        static_cast<void>(second.query({}));
                        rejected(
                          [&] {
                            second.importAcquisition(downloaded, metadata, source);
                          },
                          "Shared memory acquisition bypassed scan lease");
                        rejected(
                          [&] {
                            second.saveCatalogue("https://another.test/opds", "Concurrent");
                          },
                          "Shared memory catalogue save bypassed scan lease");
                        rejected(
                          [&] {
                            second.updateCatalogue(saved, source.uri, "Busy");
                          },
                          "Shared memory catalogue update bypassed scan lease");
                        rejected(
                          [&] {
                            second.removeCatalogue(saved);
                          },
                          "Shared memory catalogue removal bypassed scan lease");
                      }
                    })
              .complete &&
            contended,
          "Cannot exercise shared-memory mutation contention");

    const auto acquired = second.importAcquisition(downloaded, metadata, source);
    const auto cached = first.findAcquisition(source.uri, source.id, metadata.format);

    check(cached && cached->id == acquired && first.query({}).total == 2 &&
            !other.findAcquisition(source.uri, source.id, metadata.format),
          "Named in-memory acquisition was not shared or leaked to another name");
    check(second.updateCatalogue(saved, "https://changed.test/opds", "Каталог") &&
            first.catalogues()[0].title == "Каталог" && first.removeCatalogue(saved) &&
            second.findAcquisition(source.uri, source.id, metadata.format).has_value(),
          "Shared memory catalogue management damaged provenance");
    check(second.saveCatalogue(source.uri, "Restored") > saved, "Shared memory catalogue ID was reused");
  }

  LibraryStore reopened(name);

  check(reopened.identity() != firstIdentity && reopened.catalogues().empty() && reopened.query({}).total == 0,
        "Named memory data survived its final connection");

  rejected(
    [] {
      LibraryStore invalid(":memory:bad?mode=rw");
    },
    "Memory token admitted URI injection");
  rejected(
    [] {
      LibraryStore invalid(":memory:bad/path");
    },
    "Memory token admitted a filesystem path");
  rejected(
    [] {
      LibraryStore invalid(":memory:" + std::string(65, 'x'));
    },
    "Memory token exceeded bound");

  std::barrier start(3);
  std::barrier initialized(3);
  std::array<std::string, 2> identities;
  std::array<std::exception_ptr, 2> failures;
  std::vector<std::jthread> workers;

  for (std::size_t index = 0; index != identities.size(); ++index) {
    workers.emplace_back([&, index] {
      start.arrive_and_wait();
      std::unique_ptr<LibraryStore> store;

      try {
        store = std::make_unique<LibraryStore>(name + "-concurrent");
        identities[index] = store->identity();
      } catch (...) {
        failures[index] = std::current_exception();
      }

      initialized.arrive_and_wait();
    });
  }

  start.arrive_and_wait();
  initialized.arrive_and_wait();

  for (auto &worker : workers) {
    worker.join();
  }

  for (const auto &failure : failures) {
    if (failure) {
      std::rethrow_exception(failure);
    }
  }

  check(!identities[0].empty() && identities[0] == identities[1],
        "Concurrent named-memory initialization split identity");

  std::vector<std::unique_ptr<LibraryStore>> admitted;

  // reopened still owns one live name; dead weak entries from earlier phases must be reclaimed.
  for (unsigned index = 0; index != 63; ++index) {
    admitted.push_back(std::make_unique<LibraryStore>(name + "-limit-" + std::to_string(index)));
  }

  rejected(
    [&] {
      LibraryStore extra(name + "-extra");
    },
    "Shared memory registry admitted too many live names");
  admitted.pop_back();
  admitted.push_back(std::make_unique<LibraryStore>(name + "-replacement"));
  std::cout
    << "Named memory: shared services, separate names, lifetime, mutation lease and concurrent initialization passed\n";
}

} // namespace

int main() {
  try {
#ifdef _WIN32
    crossVolumeCopyPhases();
#endif
    relocatePreservesIdentity();
    relocateRejectsUnsafeInputs();
    relocateJournalRecovery();
    relocateCaseOnlyAndCrossVolume();
    owningValueMoves();
    relinkPreservesPublicationAndProvenance();
    relinkRejectsMismatchedCandidate();
    migrateVersionTwoAliases();
    opdsMigrationAndIdentity();
    opdsCataloguesAndLimits();
    opdsCatalogueManagement();
    opdsAcquisitionSeparationAndRollback();
    opdsRetentionAndLease();
    opdsSharedMemoryCatalogue();
    identityAndSearch();
    partialAndCallbacks();
    invalidAndTraversal();
    returnBounds();
    callbackPathnamesRoundTrip();
    scanLeaseAcrossStores();
    siblingRootCapacity();
    aliasParentRootResolution();
    unresolvedRootOverlap();
#ifdef _WIN32
    windowsCaseAliasRoots();
#endif
    std::cout << "Library catalogue tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
