// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/library.hpp"
#include "library_file_operation.hpp"
#include "reader/document.hpp"
#include <algorithm>
#include <atomic>
#include <limits>
#include <mutex>
#include <sqlite3.h>
#include <string_view>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#  define NOMINMAX
#  include <windows.h>
#else
#  include <cerrno>
#  include <fcntl.h>
#  include <sys/file.h>
#  include <unistd.h>
#endif

namespace reader {
namespace {
constexpr int APPLICATION_ID = 0x5244524c;
constexpr int SCHEMA_VERSION = 5;
constexpr int FILE_OPERATION_SCHEMA_VERSION = 4;
constexpr int ALIASES_SCHEMA_VERSION = 3;
constexpr std::size_t MAX_POSITION_ALIASES = 64;
constexpr std::size_t MAX_FILE_TOKEN_BYTES = 256;
constexpr int INTERMEDIATE_SCHEMA_VERSION = 2;
constexpr int PREVIOUS_SCHEMA_VERSION = 1;
constexpr std::size_t PROGRESS_INTERVAL = 128;
constexpr std::size_t MAX_FIELD_BYTES = 4096;
constexpr std::size_t MAX_PATH_BYTES = 16384;
constexpr std::size_t MAX_AUTHORS = 32;
constexpr std::size_t MAX_IDENTIFIERS = 32;
constexpr std::size_t MAX_LOCATIONS = 8;
constexpr std::size_t MAX_SOURCES = 16;
constexpr std::size_t MAX_URL_BYTES = 8192;
constexpr std::size_t MAX_MEDIA_TYPE_BYTES = 256;
constexpr std::size_t MAX_CATALOGUES = 32;
constexpr std::size_t MAX_SHARED_MEMORY_DATABASES = 64;

[[noreturn]] void limitExceeded(const char *message) {
  throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::string("Library: ") + message);
}

[[noreturn]] void fail(std::string message) {
  throw ReaderError(ErrorCode::IO_ERROR, "Library: " + std::move(message));
}

struct MemoryGate {
  std::mutex initialization;
  std::atomic_flag mutation{};
};

std::shared_ptr<MemoryGate> memoryGateFor(const std::string &name) {
  static std::mutex mutex;
  static std::unordered_map<std::string, std::weak_ptr<MemoryGate>> gates;
  std::lock_guard lock(mutex);

  std::erase_if(gates, [](const auto &entry) {
    return entry.second.expired();
  });

  if (const auto found = gates.find(name); found != gates.end()) {
    if (auto existing = found->second.lock()) {
      return existing;
    }
  }

  if (gates.size() >= MAX_SHARED_MEMORY_DATABASES) {
    limitExceeded("Too many live shared in-memory catalogues");
  }

  auto created = std::make_shared<MemoryGate>();

  gates[name] = created;

  return created;
}

// A scan spans many SQLite transactions. Keep a separate OS lease across those commits,
// including callbacks, while ordinary queries retain SQLite WAL reader concurrency.
// Never unlink the sidecar: replacing its inode would split otherwise competing leases.
class ScanLease {
public:
  explicit ScanLease(const std::filesystem::path &path, std::shared_ptr<MemoryGate> memoryGate = {})
      : memoryGate_(std::move(memoryGate)) {
    if (memoryGate_) {
      if (memoryGate_->mutation.test_and_set(std::memory_order_acquire)) {
        fail("Catalogue mutation is busy in another in-memory session");
      }

      memoryOwned_ = true;

      return;
    }

    if (path.empty()) {
      return;
    }

#ifdef _WIN32
    handle_ =
      CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

    if (handle_ == INVALID_HANDLE_VALUE) {
      const auto error = GetLastError();

      if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION) {
        fail("Catalogue scan is busy in another session");
      }

      fail("Cannot acquire catalogue scan lease: Windows error " + std::to_string(error));
    }
#else
    descriptor_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);

    if (descriptor_ < 0) {
      fail("Cannot open catalogue scan lease: errno " + std::to_string(errno));
    }

    if (::flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
      const auto error = errno;

      ::close(descriptor_);
      descriptor_ = -1;

      if (error == EWOULDBLOCK || error == EAGAIN) {
        fail("Catalogue scan is busy in another session");
      }

      fail("Cannot acquire catalogue scan lease: errno " + std::to_string(error));
    }
#endif
  }

  ~ScanLease() noexcept {
    if (memoryOwned_) {
      memoryGate_->mutation.clear(std::memory_order_release);
    }

#ifdef _WIN32
    if (handle_ != INVALID_HANDLE_VALUE) {
      CloseHandle(handle_);
    }
#else
    if (descriptor_ >= 0) {
      ::close(descriptor_);
    }
#endif
  }

  ScanLease(const ScanLease &) = delete;
  ScanLease &operator=(const ScanLease &) = delete;
  ScanLease(ScanLease &&) = delete;
  ScanLease &operator=(ScanLease &&) = delete;

private:
  std::shared_ptr<MemoryGate> memoryGate_;
  bool memoryOwned_{};
#ifdef _WIN32
  HANDLE handle_{INVALID_HANDLE_VALUE};
#else
  int descriptor_{-1};
#endif
};

std::string pathText(const std::filesystem::path &path) {
  const auto text = path.generic_u8string();

  return {reinterpret_cast<const char *>(text.data()), text.size()};
}

std::filesystem::path textPath(const std::string &text) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t *>(text.data()), text.size()));
}

// Schema v1 simple fold: ASCII, Latin-1 capitals and Russian/Ukrainian Cyrillic.
// Other valid UTF-8 scalars are preserved, without normalization or locale dependence.
std::string fold(std::string_view text) {
  std::string result;

  for (std::size_t i = 0; i < text.size();) {
    const auto first = static_cast<unsigned char>(text[i++]);
    char32_t cp = first;
    unsigned continuation = 0;

    if (first >= 0xc2 && first <= 0xdf) {
      cp = first & 0x1f;
      continuation = 1;
    } else if (first >= 0xe0 && first <= 0xef) {
      cp = first & 0x0f;
      continuation = 2;
    } else if (first >= 0xf0 && first <= 0xf4) {
      cp = first & 7;
      continuation = 3;
    } else if (first >= 0x80 || first == 0) {
      fail("Invalid UTF-8 text");
    }

    if (i + continuation > text.size()) {
      fail("Invalid UTF-8 text");
    }

    for (unsigned j = 0; j < continuation; ++j) {
      const auto next = static_cast<unsigned char>(text[i++]);

      if ((next & 0xc0) != 0x80) {
        fail("Invalid UTF-8 text");
      }

      cp = (cp << 6) | (next & 0x3f);
    }

    if ((continuation == 1 && cp < 0x80) || (continuation == 2 && cp < 0x800) || (continuation == 3 && cp < 0x10000) ||
        cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
      fail("Invalid UTF-8 text");
    }

    if ((cp >= U'A' && cp <= U'Z') || (cp >= 0xc0 && cp <= 0xde && cp != 0xd7) || (cp >= 0x410 && cp <= 0x42f)) {
      cp += 32;
    } else if (cp >= 0x400 && cp <= 0x40f) {
      cp += 80;
    }

    if (cp < 0x80) {
      result.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      result.push_back(static_cast<char>(0xc0 | (cp >> 6)));
      result.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp < 0x10000) {
      result.push_back(static_cast<char>(0xe0 | (cp >> 12)));
      result.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      result.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
      result.push_back(static_cast<char>(0xf0 | (cp >> 18)));
      result.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
      result.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      result.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
  }

  return result;
}

void validateText(std::string_view text, std::size_t maximum, bool nonempty, const char *description) {
  if ((nonempty && text.empty()) || text.size() > maximum) {
    fail(std::string("Invalid ") + description + " length");
  }

  static_cast<void>(fold(text));
}

void validateCatalogueUrl(const std::string &url) {
  validateText(url, MAX_URL_BYTES, true, "catalogue URL");

  const auto prefix = url.starts_with("https://") ? 8U : url.starts_with("http://") ? 7U : 0U;
  const auto end = url.find_first_of("/?#", prefix);
  const auto authority = url.substr(prefix, end == std::string::npos ? std::string::npos : end - prefix);

  if (prefix == 0 || authority.empty() || authority.find('@') != std::string::npos ||
      url.find('#') != std::string::npos || std::ranges::any_of(url, [](unsigned char value) {
        return value <= 0x20 || value == 0x7f;
      })) {
    fail("Catalogue URL must be normalized HTTP(S), without user information, fragment or controls");
  }
}

void validateAcquisitionKey(const std::string &url, const std::string &entryId, const std::string &format) {
  validateCatalogueUrl(url);
  validateText(entryId, MAX_FIELD_BYTES, true, "provider entry ID");
  validateText(format, MAX_FIELD_BYTES, true, "acquisition format");
}

bool boundedMetadata(const BookMetadata &metadata);

void validateAcquisitionMetadata(const BookMetadata &metadata, const MetadataLimits &limits) {
  if (!boundedMetadata(metadata)) {
    limitExceeded("Acquisition metadata exceeds catalogue bounds");
  }

  if (metadata.title.empty() || metadata.format.empty() || metadata.authors.size() > limits.maxAuthors ||
      metadata.identifiers.size() > limits.maxIdentifiers) {
    fail("Invalid acquisition metadata");
  }

  auto remaining = std::min<std::size_t>(64 * 1024, limits.maxRetainedBytes);
  const auto validate = [&](const std::string &text) {
    if (text.size() > limits.maxTextBytes || text.size() > remaining) {
      limitExceeded("Acquisition metadata exceeds field or retained-byte bounds");
    }

    remaining -= text.size();
    static_cast<void>(fold(text));
  };

  for (const auto *text : {&metadata.title, &metadata.series, &metadata.volume, &metadata.language, &metadata.format,
                           &metadata.diagnostic}) {
    validate(*text);
  }

  for (const auto &author : metadata.authors) {
    validate(author);
  }

  for (const auto &identifier : metadata.identifiers) {
    validate(identifier.scheme);
    validate(identifier.value);
  }
}

std::string pathKey(const std::filesystem::path &path) {
  // Preserve the actual path spelling: providers may distinguish case even on Windows.
  return pathText(path);
}

std::string boundedText(std::string text, std::size_t maximum) {
  if (text.size() <= maximum) {
    return text;
  }

  auto end = maximum;

  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
    --end;
  }

  text.resize(end);

  return text;
}

bool boundedMetadata(const BookMetadata &metadata) {
  const auto fits = [](const std::string &text) {
    return text.size() <= MAX_FIELD_BYTES;
  };

  if (metadata.authors.size() > MAX_AUTHORS || metadata.identifiers.size() > MAX_IDENTIFIERS || !fits(metadata.title) ||
      !fits(metadata.series) || !fits(metadata.volume) || !fits(metadata.language) || !fits(metadata.format) ||
      !fits(metadata.diagnostic)) {
    return false;
  }

  return std::ranges::all_of(metadata.authors, fits) &&
         std::ranges::all_of(metadata.identifiers, [&](const auto &identifier) {
           return fits(identifier.scheme) && fits(identifier.value);
         });
}

bool overlaps(const std::string &left, const std::string &right) {
  const auto prefix = [](const std::string &a, const std::string &b) {
    return b.starts_with(a) && (b.size() == a.size() || a.ends_with('/') || b[a.size()] == '/');
  };

  return prefix(left, right) || prefix(right, left);
}

#ifdef _WIN32
// Windows case-insensitive equivalence includes characters outside the search fold.
// Compare each root to the other's ancestors, rather than comparing shared ancestors:
// sibling directories are separate roots even though they share a physical parent.
bool physicallyOverlappingRoots(const std::filesystem::path &left, const std::filesystem::path &right) {
  constexpr unsigned MAX_ANCESTOR_CHECKS = 256;

  const auto hasEquivalentAncestor = [](std::filesystem::path candidate, const std::filesystem::path &target) {
    for (unsigned depth = 0; depth < MAX_ANCESTOR_CHECKS; ++depth) {
      std::error_code error;

      if (std::filesystem::equivalent(candidate, target, error)) {
        return true;
      }

      const auto parent = candidate.parent_path();

      if (parent.empty() || parent == candidate) {
        return false;
      }

      candidate = parent;
    }

    limitExceeded("Root ancestry exceeds overlap-check bound");
  };

  return hasEquivalentAncestor(left, right) || hasEquivalentAncestor(right, left);
}

bool windowsRootsOverlap(const std::filesystem::path &left, const std::filesystem::path &right, bool bothResolved) {
  const auto ordinalEqual = [](std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) {
      return false;
    }

    const auto comparison =
      CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE);

    if (comparison == 0) {
      fail("Cannot compare canonical Windows roots");
    }

    return comparison == CSTR_EQUAL;
  };

  const auto a = left.generic_wstring();
  const auto b = right.generic_wstring();
  const auto prefix = [&ordinalEqual](std::wstring_view parent, std::wstring_view child) {
    return parent.size() <= child.size() &&
           (parent.size() == child.size() || parent.ends_with(L'/') || child[parent.size()] == L'/') &&
           ordinalEqual(parent, child.substr(0, parent.size()));
  };

  if (prefix(a, b) || prefix(b, a)) {
    return true;
  }

  // Only canonical paths resolve junctions. A permission fallback on either side cannot
  // prove disjointness from native spelling, even within the same drive or UNC root.
  if (bothResolved && ordinalEqual(left.root_name().native(), right.root_name().native())) {
    return false;
  }

  return physicallyOverlappingRoots(left, right);
}

#endif

class Statement {
public:
  Statement(sqlite3 *db, const char *sql) : db_(db) {
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt_, nullptr) != SQLITE_OK) {
      fail(sqlite3_errmsg(db_));
    }
  }

  ~Statement() {
    sqlite3_finalize(stmt_);
  }

  Statement(const Statement &) = delete;
  Statement &operator=(const Statement &) = delete;

  void bind(int index, std::string_view value) {
    if (sqlite3_bind_text(stmt_, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT) != SQLITE_OK) {
      fail(sqlite3_errmsg(db_));
    }
  }

  void bind(int index, std::int64_t value) {
    if (sqlite3_bind_int64(stmt_, index, value) != SQLITE_OK) {
      fail(sqlite3_errmsg(db_));
    }
  }

  bool step() {
    const auto result = sqlite3_step(stmt_);

    if (result != SQLITE_ROW && result != SQLITE_DONE) {
      fail(sqlite3_errmsg(db_));
    }

    return result == SQLITE_ROW;
  }

  std::string text(int column, std::size_t limit = MAX_FIELD_BYTES, std::size_t *budget = nullptr) const {
    const auto length = sqlite3_column_bytes(stmt_, column);

    if (length < 0 || static_cast<std::size_t>(length) > limit ||
        (budget && static_cast<std::size_t>(length) > *budget)) {
      limitExceeded("Database text exceeds field/page bounds");
    }

    if (budget) {
      *budget -= static_cast<std::size_t>(length);
    }

    const auto *value = sqlite3_column_text(stmt_, column);

    return value ? std::string(reinterpret_cast<const char *>(value), static_cast<std::size_t>(length)) : std::string{};
  }

  std::int64_t number(int column) const {
    return sqlite3_column_int64(stmt_, column);
  }

private:
  sqlite3 *db_{};
  sqlite3_stmt *stmt_{};
};

void execute(sqlite3 *db, const char *sql) {
  if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
    fail(sqlite3_errmsg(db));
  }
}

std::int64_t scalar(sqlite3 *db, const char *sql) {
  Statement statement(db, sql);

  if (!statement.step()) {
    fail("Missing scalar result");
  }

  return statement.number(0);
}

class Transaction {
public:
  explicit Transaction(sqlite3 *db) : db_(db) {
    execute(db_, "BEGIN IMMEDIATE");
  }

  ~Transaction() {
    if (!committed_) {
      sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
  }

  void commit() {
    execute(db_, "COMMIT");
    committed_ = true;
  }

private:
  sqlite3 *db_;
  bool committed_{};
};

struct Access {
  explicit Access(bool &active) : active_(active) {
    if (active_) {
      fail("Store reentry is not supported");
    }

    active_ = true;
  }

  ~Access() {
    active_ = false;
  }

  bool &active_;
};
} // namespace

struct LibraryStore::Impl {
  sqlite3 *db{};
  LibraryLimits limits;
  std::filesystem::path scanLockPath;
  std::shared_ptr<MemoryGate> memoryGate;
  mutable bool active{};
  bool inMemory{};
  std::string recoveryNotice;
  std::stop_token recoveryStop;

  ~Impl() {
    sqlite3_close(db);
  }

  void observeFile(const std::filesystem::directory_entry &entry, const std::string &rootKey, std::int64_t generation,
                   std::stop_token stop, LibraryScanProgress &result, bool &limited, bool &walkFailed,
                   std::size_t &publicationCount) {
    const auto recordError = [&result](std::string message) {
      ++result.errors;
      result.message = boundedText(std::move(message), MAX_FIELD_BYTES);
    };
    std::error_code error;
    const auto path = pathKey(entry.path());
    if (path.size() > MAX_PATH_BYTES) {
      walkFailed = true;
      recordError("Book path exceeds catalogue byte limit");

      return;
    }

    const auto size = entry.file_size(error);
    const auto modified = error ? std::filesystem::file_time_type{} : entry.last_write_time(error);

    if (error || size > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max())) {
      walkFailed = true;
      recordError("Cannot stat book: " + path);

      return;
    }

    Statement previous(db, "SELECT publication,size,modified,retry FROM local_locations WHERE path=?");

    previous.bind(1, path);

    const bool exists = previous.step();
    const auto id = exists ? previous.number(0) : 0;
    const auto ticks = static_cast<std::int64_t>(modified.time_since_epoch().count());
    const bool unchanged = exists && previous.number(3) == 0 && previous.number(1) == static_cast<std::int64_t>(size) &&
                           previous.number(2) == ticks;

    if (exists && previous.step()) {
      fail("Duplicate local path identity");
    }

    if (!exists && publicationCount >= limits.maxEntries) {
      limited = true;
      result.message = "Library publication limit reached";

      return;
    }

    BookMetadata metadata;
    bool readable = true;

    if (!unchanged) {
      try {
        metadata = readBookMetadata(entry.path(), limits.metadata, stop);
      } catch (const ReaderError &failure) {
        readable = false;
        walkFailed = true;

        if (!stop.stop_requested()) {
          recordError(failure.what());
        }

        if (!exists) {
          metadata.title = boundedText(pathText(entry.path().stem()), limits.metadata.maxTextBytes);
          metadata.format = boundedText(pathText(entry.path().extension()), limits.metadata.maxTextBytes);
          metadata.diagnostic = boundedText(failure.what(), MAX_FIELD_BYTES);
        }
      }

      if (readable && !boundedMetadata(metadata)) {
        metadata = {};
        metadata.title = boundedText(pathText(entry.path().stem()), limits.metadata.maxTextBytes);
        metadata.format = boundedText(pathText(entry.path().extension()), limits.metadata.maxTextBytes);
        metadata.diagnostic = "Metadata exceeds catalogue field/count bounds";
      }

      if (readable && !metadata.diagnostic.empty()) {
        recordError(metadata.diagnostic);
      }
    }

    if (stop.stop_requested()) {
      result.cancelled = true;
      result.message = "Library scan cancelled";

      return;
    }

    // Each record commits before progress is published. A read failure preserves existing
    // metadata and its old fingerprint so a later scan retries extraction.
    Transaction transaction(db);
    auto publication = id;

    if (!exists) {
      execute(db, "INSERT INTO publications DEFAULT VALUES");
      publication = sqlite3_last_insert_rowid(db);

      Statement source(db, "INSERT INTO source_origins VALUES(?,'local',?,?)");

      source.bind(1, publication);
      source.bind(2, path);
      source.bind(3, pathText(entry.path()));
      source.step();
    }

    if (!unchanged && (readable || !exists)) {
      writeMetadata(publication, metadata, path);
    }

    Statement location(
      db, "INSERT INTO local_locations(path,publication,root,available,size,modified,seen,retry) "
          "VALUES(?,?,?,1,?,?,?,?) "
          "ON CONFLICT(path) DO UPDATE SET root=excluded.root,available=1,seen=excluded.seen,retry=excluded.retry,"
          "size=CASE WHEN ? THEN excluded.size ELSE size END,modified=CASE WHEN ? THEN "
          "excluded.modified ELSE modified END");

    location.bind(1, path);
    location.bind(2, publication);
    location.bind(3, rootKey);
    location.bind(4, static_cast<std::int64_t>(size));
    location.bind(5, ticks);
    location.bind(6, generation);
    location.bind(7, static_cast<std::int64_t>(!readable));
    location.bind(8, static_cast<std::int64_t>(readable));
    location.bind(9, static_cast<std::int64_t>(readable));
    location.step();
    transaction.commit();

    if (!exists) {
      ++publicationCount;
    }

    if (unchanged) {
      ++result.unchanged;
    } else {
      ++result.indexed;
    }
  }

  LibraryBook readBook(Statement &books, std::size_t &budget) const {
    LibraryBook book;
    const auto id = books.number(0);

    book.id = static_cast<std::uint64_t>(id);
    book.metadata.title = books.text(1, MAX_FIELD_BYTES, &budget);
    book.metadata.series = books.text(2, MAX_FIELD_BYTES, &budget);
    book.metadata.volume = books.text(3, MAX_FIELD_BYTES, &budget);
    book.metadata.language = books.text(4, MAX_FIELD_BYTES, &budget);
    book.metadata.format = books.text(5, MAX_FIELD_BYTES, &budget);
    book.metadata.embedded = books.number(6) != 0;
    book.metadata.diagnostic = books.text(7, MAX_FIELD_BYTES, &budget);

    Statement authors(db, "SELECT name FROM authors WHERE publication=? ORDER BY rowid LIMIT 33");

    authors.bind(1, id);

    while (authors.step()) {
      if (book.metadata.authors.size() >= MAX_AUTHORS) {
        limitExceeded("Author count exceeds catalogue bound");
      }

      book.metadata.authors.push_back(authors.text(0, MAX_FIELD_BYTES, &budget));
    }

    Statement identifiers(db, "SELECT scheme,value FROM identifiers WHERE publication=? ORDER BY rowid LIMIT 33");

    identifiers.bind(1, id);

    while (identifiers.step()) {
      if (book.metadata.identifiers.size() >= MAX_IDENTIFIERS) {
        limitExceeded("Identifier count exceeds catalogue bound");
      }

      book.metadata.identifiers.push_back(
        {identifiers.text(0, MAX_FIELD_BYTES, &budget), identifiers.text(1, MAX_FIELD_BYTES, &budget)});
    }

    Statement locations(db, "SELECT path,available,size,modified FROM local_locations WHERE publication=? LIMIT 9");

    locations.bind(1, id);

    while (locations.step()) {
      if (book.locations.size() >= MAX_LOCATIONS) {
        limitExceeded("Location count exceeds catalogue bound");
      }

      book.locations.push_back({textPath(locations.text(0, MAX_PATH_BYTES, &budget)), locations.number(1) != 0,
                                static_cast<std::uintmax_t>(locations.number(2)), locations.number(3)});
    }

    Statement sources(
      db, "SELECT s.kind,s.id,s.uri,CASE WHEN s.kind='opds' THEN a.acquisition_uri ELSE '' END,"
          "CASE WHEN s.kind='opds' THEN a.media_type ELSE '' END,CASE WHEN s.kind='opds' THEN a.cover_uri ELSE '' END "
          "FROM source_origins s LEFT JOIN opds_acquisitions a ON a.publication=s.publication "
          "WHERE s.publication=? ORDER BY s.rowid LIMIT 17");

    sources.bind(1, id);

    while (sources.step()) {
      if (book.sources.size() >= MAX_SOURCES) {
        limitExceeded("Source count exceeds catalogue bound");
      }

      book.sources.push_back({sources.text(0, MAX_FIELD_BYTES, &budget), sources.text(1, MAX_PATH_BYTES, &budget),
                              sources.text(2, MAX_PATH_BYTES, &budget), sources.text(3, MAX_URL_BYTES, &budget),
                              sources.text(4, MAX_MEDIA_TYPE_BYTES, &budget), sources.text(5, MAX_URL_BYTES, &budget)});
    }

    Statement aliases(db, "SELECT a.path FROM position_aliases a WHERE a.publication=? AND NOT EXISTS("
                          "SELECT 1 FROM local_locations l WHERE l.path=a.path AND l.publication<>a.publication) "
                          "ORDER BY a.rowid LIMIT 65");

    aliases.bind(1, id);

    while (aliases.step()) {
      if (book.positionAliases.size() >= 64) {
        limitExceeded("Position alias count exceeds catalogue bound");
      }

      book.positionAliases.push_back(textPath(aliases.text(0, MAX_PATH_BYTES, &budget)));
    }

    return book;
  }

  void replaceLocation(std::int64_t publication, const std::filesystem::path &oldPath,
                       const std::filesystem::path &newPath) {
    const auto oldKey = pathKey(oldPath);
    const auto key = pathKey(newPath);
    Statement occupied(db, "SELECT publication FROM local_locations WHERE path=?");
    occupied.bind(1, key);

    if (occupied.step()) {
      fail("Selected path already belongs to a library publication");
    }

    Statement count(db, "SELECT count(*) FROM position_aliases WHERE publication=? AND path<>?");
    count.bind(1, publication);
    count.bind(2, oldKey);
    if (!count.step() || count.number(0) >= static_cast<std::int64_t>(MAX_POSITION_ALIASES)) {
      limitExceeded("Position alias limit reached");
    }

    Statement alias(db, "INSERT OR IGNORE INTO position_aliases(publication,path) VALUES(?,?)");
    alias.bind(1, publication);
    alias.bind(2, oldKey);
    alias.step();

    Statement update(db,
                     "UPDATE local_locations SET path=?,root=NULL,available=1,seen=0 WHERE publication=? AND path=?");
    update.bind(1, key);
    update.bind(2, publication);
    update.bind(3, oldKey);
    update.step();
    if (sqlite3_changes(db) != 1) {
      fail("Publication location changed while linking");
    }

    Statement local(db, "UPDATE source_origins SET id=?,uri=? WHERE publication=? AND kind='local'");
    local.bind(1, key);
    local.bind(2, key);
    local.bind(3, publication);
    local.step();

    // Refresh the filename fallback and path search without changing embedded metadata or OPDS provenance.
    Statement row(db, "SELECT id,title,series,volume,language,format,embedded,diagnostic FROM publications WHERE id=?");
    row.bind(1, publication);
    if (!row.step()) {
      fail("Missing publication metadata");
    }
    auto budget = limits.maxPageBytes;
    auto book = readBook(row, budget);
    if (!book.metadata.embedded && book.metadata.title == pathText(oldPath.stem())) {
      book.metadata.title = boundedText(pathText(newPath.stem()), limits.metadata.maxTextBytes);
    }
    writeMetadata(publication, book.metadata, key);
  }

  void checkLocation(std::int64_t publication, const std::string &oldKey, std::int64_t size, std::int64_t modified) {
    Statement previous(db, "SELECT size,modified FROM local_locations WHERE publication=? AND path=?");
    previous.bind(1, publication);
    previous.bind(2, oldKey);
    if (!previous.step() || previous.number(0) != size || previous.number(1) != modified) {
      fail("Recorded source changed; pending file operation needs attention");
    }
  }

  void clearFileOperation() {
    Transaction transaction(db);
    execute(db, "DELETE FROM file_operations WHERE slot=1");
    transaction.commit();
  }

#ifdef _WIN32
  bool copySourceOriginal(const std::filesystem::path &oldPath, const std::string &sourceToken) {
    const auto identity = detail::libraryFileIdentity(oldPath);
    if (identity == std::optional(sourceToken))
      return true;
    const auto timeSeparator = sourceToken.rfind(':');
    const auto sizeSeparator = timeSeparator == std::string::npos || timeSeparator == 0
                                 ? std::string::npos
                                 : sourceToken.rfind(':', timeSeparator - 1);
    if (sizeSeparator == std::string::npos)
      fail("Invalid original copy identity in journal");
    const auto originalKey = sourceToken.substr(0, sizeSeparator);
    if (identity && detail::libraryFileKey(oldPath) == std::optional(originalKey)) {
      fail("Original book changed after copying; both versions and the journal were preserved");
    }
    return false;
  }
#endif

  void copyCleanup(std::int64_t publication, const std::filesystem::path &oldPath, const std::filesystem::path &target,
                   const std::string &sourceToken, const std::string &copyToken, std::int64_t size,
                   std::int64_t modified, std::stop_token stop) {
#ifdef _WIN32
    checkLocation(publication, pathKey(target), size, modified);
    detail::LibraryFileMove finalCopy(target, target);
    if (finalCopy.identity() != copyToken)
      fail("Verified destination changed; original and journal were preserved");
    if (copySourceOriginal(oldPath, sourceToken)) {
      detail::LibraryFileMove source(oldPath, oldPath);
      if (source.identity() != sourceToken || !source.sameBytes(finalCopy, stop)) {
        fail("Source and verified destination differ; neither file was deleted");
      }
      source.eraseOwned(source.fileKey());
    }
    // A missing/reoccupied former name is never a deletion target.
    clearFileOperation();
    recoveryNotice = "Recovered cross-volume cleanup; the verified destination is available.";
#else
    (void)publication;
    (void)oldPath;
    (void)target;
    (void)sourceToken;
    (void)copyToken;
    (void)size;
    (void)modified;
    (void)stop;
    fail("Identity-safe cross-volume recovery is only supported on Windows; files were preserved");
#endif
  }

  void recoverCopy(std::int64_t publication, const std::filesystem::path &oldPath, const std::filesystem::path &target,
                   const std::string &sourceToken, std::int64_t size, std::int64_t modified, const std::string &phase,
                   const std::filesystem::path &temporary, const std::string &temporaryKey,
                   const std::string &copyToken, std::stop_token stop) {
#ifdef _WIN32
    if (!temporary.is_absolute() || temporary.lexically_normal() != temporary ||
        temporary.parent_path() != target.parent_path() || temporary == target || temporary == oldPath) {
      fail("Invalid temporary path in pending copy journal");
    }
    if (phase == "CLEANUP") {
      copyCleanup(publication, oldPath, target, sourceToken, copyToken, size, modified, stop);
      return;
    }
    checkLocation(publication, pathKey(oldPath), size, modified);
    const bool sourceOriginal = copySourceOriginal(oldPath, sourceToken);
    if (phase == "PREPARED" || phase == "COPYING") {
      if (!sourceOriginal)
        fail("Copy source changed; pending files were preserved");
      detail::LibraryFileMove source(oldPath, oldPath);
      if (source.identity() != sourceToken)
        fail("Copy source changed while acquiring recovery ownership");
      const auto existingKey = detail::libraryFileKey(temporary);
      if (existingKey) {
        if (temporaryKey.empty() || *existingKey != temporaryKey) {
          fail("Unclaimed or replaced temporary file was preserved for inspection");
        }
        detail::LibraryFileMove ownedTemporary(temporary, temporary);
        ownedTemporary.eraseOwned(temporaryKey, false);
      }
      clearFileOperation();
      recoveryNotice = "Interrupted copy cancelled; the original book remains at its previous location.";
      return;
    }
    if (phase != "VERIFIED" || copyToken.empty() || temporaryKey.empty())
      fail("Invalid pending copy phase");
    const auto finalIdentity = detail::libraryFileIdentity(target);
    const auto tempIdentity = detail::libraryFileIdentity(temporary);
    if (finalIdentity == std::optional(copyToken)) {
      if (tempIdentity == std::optional(copyToken))
        fail("Verified copy has ambiguous temporary and final names");
    } else {
      if (finalIdentity || tempIdentity != std::optional(copyToken)) {
        fail("Verified destination missing or occupied; source and journal were preserved");
      }
      detail::LibraryFileMove verified(temporary, temporary);
      if (verified.fileKey() != temporaryKey || verified.identity() != copyToken)
        fail("Verified temporary copy changed");
      if (sourceOriginal) {
        detail::LibraryFileMove source(oldPath, oldPath);
        if (source.identity() != sourceToken || !source.sameBytes(verified, stop))
          fail("Verified copy bytes differ from source");
      }
      verified.publishTo(target);
    }
    {
      detail::LibraryFileMove finalCopy(target, target);
      if (finalCopy.identity() != copyToken)
        fail("Published copy changed while acquiring recovery ownership");
      if (sourceOriginal) {
        detail::LibraryFileMove source(oldPath, oldPath);
        if (source.identity() != sourceToken || !source.sameBytes(finalCopy, stop))
          fail("Published copy bytes differ from source");
      }
      Transaction catalogue(db);
      replaceLocation(publication, oldPath, target);
      execute(db, "UPDATE file_operations SET phase='CLEANUP' WHERE slot=1");
      catalogue.commit();
    }
    copyCleanup(publication, oldPath, target, sourceToken, copyToken, size, modified, stop);
#else
    (void)publication;
    (void)oldPath;
    (void)target;
    (void)sourceToken;
    (void)size;
    (void)modified;
    (void)phase;
    (void)temporary;
    (void)temporaryKey;
    (void)copyToken;
    (void)stop;
    fail("Identity-safe cross-volume recovery is only supported on Windows; files were preserved");
#endif
  }

  void recoverFileOperation(std::stop_token stop = {}) {
    if (!stop.stop_possible())
      stop = recoveryStop;
    if (scalar(db, "SELECT count(*) FROM file_operations") == 0)
      return;
    if (inMemory || scalar(db, "SELECT count(*) FROM file_operations") != 1) {
      fail("Invalid pending file operation journal");
    }
    Statement row(db, "SELECT "
                      "publication,old_path,new_path,file_token,size,modified,case_only,kind,phase,temp_path,temp_key,"
                      "copy_token FROM file_operations WHERE slot=1");
    if (!row.step())
      fail("Invalid pending file operation journal");
    const auto publication = row.number(0);
    const auto oldPath = textPath(row.text(1, MAX_PATH_BYTES));
    const auto newPath = textPath(row.text(2, MAX_PATH_BYTES));
    const auto token = row.text(3, MAX_FILE_TOKEN_BYTES);
    const auto size = row.number(4);
    const auto modified = row.number(5);
    const bool caseOnly = row.number(6) != 0;
    const auto kind = row.text(7, 16);
    const auto phase = row.text(8, 16);
    const auto temporary = textPath(row.text(9, MAX_PATH_BYTES));
    const auto temporaryKey = row.text(10, MAX_FILE_TOKEN_BYTES);
    const auto copiedToken = row.text(11, MAX_FILE_TOKEN_BYTES);
    if (publication <= 0 || token.empty() || !oldPath.is_absolute() || !newPath.is_absolute() ||
        oldPath.lexically_normal() != oldPath || newPath.lexically_normal() != newPath || oldPath == newPath ||
        row.step()) {
      fail("Invalid pending file operation journal");
    }

    if (kind == "copy") {
      recoverCopy(publication, oldPath, newPath, token, size, modified, phase, temporary, temporaryKey, copiedToken,
                  stop);
      return;
    }
    if (kind != "rename")
      fail("Unknown pending file operation kind");
    checkLocation(publication, pathKey(oldPath), size, modified);
    const auto oldIdentity = detail::libraryFileIdentity(oldPath);
    const auto newIdentity = detail::libraryFileIdentity(newPath);
    const bool oldMatches = oldIdentity == std::optional(token);
    const bool newMatches = newIdentity == std::optional(token);
    const bool renamedCase = caseOnly && oldMatches && newMatches && detail::libraryExactFileName(newPath) &&
                             !detail::libraryExactFileName(oldPath);
    const bool originalCase = caseOnly && oldMatches && newMatches && detail::libraryExactFileName(oldPath) &&
                              !detail::libraryExactFileName(newPath);

    if ((oldMatches && !newIdentity) || originalCase) {
      Transaction transaction(db);
      execute(db, "DELETE FROM file_operations WHERE slot=1");
      transaction.commit();
      recoveryNotice = "Interrupted move kept the original book location.";
      return;
    }
    if ((newMatches && !oldMatches) || renamedCase) {
      // Recovery never renames or deletes any book. Hold the verified target through its DB commit.
      detail::LibraryFileMove held(newPath, newPath);
      if (held.identity() != token)
        fail("Recovery target changed while acquiring its handle");
      std::error_code error;
      const auto currentSize = std::filesystem::file_size(newPath, error);
      const auto currentTime =
        error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(newPath, error);
      if (error || currentSize != static_cast<std::uintmax_t>(size) ||
          currentTime.time_since_epoch().count() != modified) {
        fail("Recovery target version changed; both book paths were preserved");
      }
      Transaction transaction(db);
      checkLocation(publication, pathKey(oldPath), size, modified);
      replaceLocation(publication, oldPath, newPath);
      execute(db, "DELETE FROM file_operations WHERE slot=1");
      transaction.commit();
      recoveryNotice = "Recovered an interrupted book move; reading positions remain available.";
      return;
    }
    fail("Interrupted book move is ambiguous; both paths were preserved: " + pathText(oldPath) + " -> " +
         pathText(newPath));
  }

  void writeMetadata(std::int64_t id, const BookMetadata &metadata, const std::string &path) {
    std::string search = metadata.title + '\n' + metadata.series + '\n' + metadata.language + '\n' + path;
    std::string authorSort;

    for (const auto &author : metadata.authors) {
      search += '\n' + author;
      authorSort += author + '\n';
    }

    for (const auto &identifier : metadata.identifiers) {
      search += '\n' + identifier.scheme + '\n' + identifier.value;
    }

    Statement update(db, "UPDATE publications SET title=?,series=?,volume=?,language=?,format=?,embedded=?,"
                         "diagnostic=?,search=?,title_sort=?,author_sort=?,format_sort=? WHERE id=?");

    update.bind(1, metadata.title);
    update.bind(2, metadata.series);
    update.bind(3, metadata.volume);
    update.bind(4, metadata.language);
    update.bind(5, metadata.format);
    update.bind(6, static_cast<std::int64_t>(metadata.embedded));
    update.bind(7, metadata.diagnostic);
    update.bind(8, fold(search));
    update.bind(9, fold(metadata.title));
    update.bind(10, fold(authorSort));
    update.bind(11, fold(metadata.format));
    update.bind(12, id);
    update.step();

    Statement removeAuthors(db, "DELETE FROM authors WHERE publication=?");
    Statement removeIdentifiers(db, "DELETE FROM identifiers WHERE publication=?");

    removeAuthors.bind(1, id);
    removeAuthors.step();
    removeIdentifiers.bind(1, id);
    removeIdentifiers.step();

    for (const auto &author : metadata.authors) {
      Statement add(db, "INSERT INTO authors(publication,name) VALUES(?,?)");

      add.bind(1, id);
      add.bind(2, author);
      add.step();
    }

    for (const auto &identifier : metadata.identifiers) {
      Statement add(db, "INSERT INTO identifiers(publication,scheme,value) VALUES(?,?,?)");

      add.bind(1, id);
      add.bind(2, identifier.scheme);
      add.bind(3, identifier.value);
      add.step();
    }
  }
};

LibraryStore::LibraryStore(std::filesystem::path database, LibraryLimits limits, std::stop_token stop)
    : impl_(std::make_unique<Impl>()) {
  impl_->recoveryStop = stop;
  if (limits.maxFiles == 0 || limits.maxFiles > 1000000 || limits.maxEntries == 0 || limits.maxEntries > 100000 ||
      limits.maxDepth > 256 || limits.maxRoots == 0 || limits.maxRoots > 64 || limits.maxPageBytes == 0 ||
      limits.maxPageBytes > 4 * 1024 * 1024 || limits.maxDatabaseBytes < 1024 * 1024 ||
      limits.maxDatabaseBytes > 16ULL * 1024 * 1024 * 1024 || limits.metadata.maxTextBytes > MAX_FIELD_BYTES ||
      limits.metadata.maxMetadataBytes > 64 * 1024 * 1024 || limits.metadata.maxReadBytes > 256 * 1024 * 1024 ||
      limits.metadata.maxZipEntries > 1000000 || limits.maxCatalogues == 0 || limits.maxCatalogues > MAX_CATALOGUES ||
      limits.maxAcquisitionBytes == 0 || limits.maxAcquisitionBytes > 2ULL * 1024 * 1024 * 1024 ||
      limits.maxAcquisitions == 0 || limits.maxAcquisitions > 100000 || limits.maxAcquisitionTotalBytes == 0 ||
      limits.maxAcquisitionTotalBytes > 64ULL * 1024 * 1024 * 1024) {
    fail("Invalid catalogue limits");
  }

  impl_->limits = limits;

  const auto requestedName = pathText(database);
  const bool isolatedMemory = requestedName == ":memory:";
  const bool sharedMemory = requestedName.starts_with(":memory:") && !isolatedMemory;
  const bool inMemory = isolatedMemory || sharedMemory;
  impl_->inMemory = inMemory;
  std::string memoryUri;
  std::unique_lock<std::mutex> initialization;

  if (sharedMemory) {
    const auto token = requestedName.substr(std::string_view(":memory:").size());

    if (token.empty() || token.size() > 64 || !std::ranges::all_of(token, [](unsigned char value) {
          return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') ||
                 value == '-';
        })) {
      fail("Invalid shared in-memory catalogue token");
    }

    impl_->memoryGate = memoryGateFor(token);
    initialization = std::unique_lock(impl_->memoryGate->initialization);
    memoryUri = "file:reader-memory-" + token + "?mode=memory&cache=shared";
  }

  if (!inMemory && !database.parent_path().empty()) {
    std::error_code error;

    std::filesystem::create_directories(database.parent_path(), error);

    if (error) {
      fail("Cannot create database parent: " + error.message());
    }
  }

  if (!inMemory) {
    std::error_code error;
    const auto canonical = std::filesystem::weakly_canonical(std::filesystem::absolute(database, error), error);

    if (error || canonical.empty()) {
      fail("Cannot resolve catalogue database path");
    }

    database = canonical;
    impl_->scanLockPath = canonical;
    impl_->scanLockPath += ".scan.lock";
  }

  const auto name = sharedMemory ? memoryUri : pathText(database);
  const int flags =
    SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX | (sharedMemory ? SQLITE_OPEN_URI : 0);

  if (sqlite3_open_v2(name.c_str(), &impl_->db, flags, nullptr) != SQLITE_OK) {
    fail(impl_->db ? sqlite3_errmsg(impl_->db) : "Cannot open database");
  }

  auto *db = impl_->db;

  sqlite3_busy_timeout(db, 200);
  sqlite3_limit(db, SQLITE_LIMIT_LENGTH, 16 * 1024 * 1024);
  sqlite3_limit(db, SQLITE_LIMIT_SQL_LENGTH, 65536);
  execute(db, "PRAGMA trusted_schema=OFF; PRAGMA foreign_keys=ON");

  const auto application = scalar(db, "PRAGMA application_id");
  const auto version = scalar(db, "PRAGMA user_version");
  const auto tables = scalar(db, "SELECT count(*) FROM sqlite_master WHERE name NOT LIKE 'sqlite_%'");
  const bool fresh = application == 0 && version == 0 && tables == 0;

  if (!fresh &&
      (application != APPLICATION_ID ||
       (version != PREVIOUS_SCHEMA_VERSION && version != INTERMEDIATE_SCHEMA_VERSION &&
        version != ALIASES_SCHEMA_VERSION && version != FILE_OPERATION_SCHEMA_VERSION && version != SCHEMA_VERSION))) {
    fail("Unrelated database or unsupported catalogue schema version");
  }

  const auto pageSize = scalar(db, "PRAGMA page_size");
  const auto pageCount = scalar(db, "PRAGMA page_count");
  const auto maxPages = static_cast<std::int64_t>(limits.maxDatabaseBytes / static_cast<std::uintmax_t>(pageSize));

  if (pageCount > maxPages) {
    fail("Database exceeds configured byte limit");
  }

  execute(db, ("PRAGMA max_page_count=" + std::to_string(maxPages)).c_str());

  if (!fresh && scalar(db, "SELECT count(*) FROM publications") > static_cast<std::int64_t>(limits.maxEntries)) {
    fail("Database exceeds configured publication limit");
  }

  if (!fresh) {
    Statement identity(db, "SELECT identity FROM catalogue");

    if (!identity.step() || identity.text(0).size() != 32 || identity.step()) {
      fail("Invalid catalogue identity");
    }
  }

  // Schema migration changes metadata only and must not overlap a multi-transaction scan.
  std::unique_ptr<ScanLease> migrationLease;

  if (fresh || version < SCHEMA_VERSION) {
    migrationLease = std::make_unique<ScanLease>(impl_->scanLockPath, impl_->memoryGate);
  }

  // Validate ownership/schema before changing persistent journal settings.
  execute(db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA wal_autocheckpoint=32; PRAGMA "
              "journal_size_limit=1048576");

  if (fresh) {
    Transaction transaction(db);

    execute(
      db, "CREATE TABLE catalogue(identity TEXT NOT NULL);"
          "INSERT INTO catalogue VALUES(lower(hex(randomblob(16))));"
          "CREATE TABLE roots(path TEXT PRIMARY KEY,complete INTEGER NOT NULL DEFAULT 0,diagnostic TEXT NOT NULL "
          "DEFAULT '',"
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
          "CREATE TABLE identifiers(publication INTEGER NOT NULL REFERENCES publications(id),scheme TEXT NOT "
          "NULL,value TEXT NOT NULL);"
          "CREATE INDEX identifier_publication ON identifiers(publication);"
          "CREATE TABLE local_locations(path TEXT PRIMARY KEY,publication INTEGER NOT NULL UNIQUE REFERENCES "
          "publications(id),"
          "root TEXT REFERENCES roots(path),available INTEGER NOT NULL,size INTEGER NOT NULL,modified "
          "INTEGER NOT NULL,"
          "seen INTEGER NOT NULL,retry INTEGER NOT NULL DEFAULT 0);"
          "CREATE INDEX location_root ON local_locations(root,seen);"
          "CREATE TABLE source_origins(publication INTEGER NOT NULL REFERENCES publications(id),kind TEXT NOT "
          "NULL,id TEXT NOT NULL,uri TEXT NOT NULL);"
          "CREATE INDEX origin_publication ON source_origins(publication);"
          "CREATE TABLE saved_catalogues(id INTEGER PRIMARY KEY AUTOINCREMENT,url TEXT NOT NULL UNIQUE,title TEXT "
          "NOT NULL);"
          "CREATE TABLE opds_acquisitions(catalogue TEXT NOT NULL,entry TEXT NOT NULL,format TEXT NOT NULL,"
          "publication INTEGER NOT NULL UNIQUE REFERENCES publications(id),acquisition_uri TEXT NOT NULL DEFAULT '',"
          "media_type TEXT NOT NULL DEFAULT '',cover_uri TEXT NOT NULL DEFAULT '',PRIMARY KEY(catalogue,entry,format));"
          "CREATE TABLE position_aliases(publication INTEGER NOT NULL REFERENCES publications(id),"
          "path TEXT NOT NULL,PRIMARY KEY(publication,path));"
          "CREATE TABLE file_operations(slot INTEGER PRIMARY KEY CHECK(slot=1),publication INTEGER NOT NULL REFERENCES "
          "publications(id),"
          "old_path TEXT NOT NULL,new_path TEXT NOT NULL,file_token TEXT NOT NULL,size INTEGER NOT NULL,modified "
          "INTEGER NOT NULL,"
          "case_only INTEGER NOT NULL);"
          "PRAGMA application_id=1380209228; PRAGMA user_version=4;");
    transaction.commit();
  }

  if (!fresh && version == PREVIOUS_SCHEMA_VERSION) {
    Transaction transaction(db);
    const auto current = scalar(db, "PRAGMA user_version");

    if (current == PREVIOUS_SCHEMA_VERSION) {
      // A downloaded file has no scanned root. Rebuild only this child table so existing
      // paths, publication IDs, fingerprints and root observations survive unchanged.
      execute(
        db,
        "ALTER TABLE local_locations RENAME TO previous_local_locations;"
        "CREATE TABLE local_locations(path TEXT PRIMARY KEY,publication INTEGER NOT NULL UNIQUE REFERENCES "
        "publications(id),root TEXT REFERENCES roots(path),available INTEGER NOT NULL,size INTEGER NOT NULL,"
        "modified INTEGER NOT NULL,seen INTEGER NOT NULL,retry INTEGER NOT NULL DEFAULT 0);"
        "INSERT INTO local_locations SELECT path,publication,root,available,size,modified,seen,retry "
        "FROM previous_local_locations;"
        "DROP TABLE previous_local_locations;"
        "CREATE INDEX location_root ON local_locations(root,seen);"
        "CREATE TABLE saved_catalogues(id INTEGER PRIMARY KEY AUTOINCREMENT,url TEXT NOT NULL UNIQUE,"
        "title TEXT NOT NULL);"
        "CREATE TABLE opds_acquisitions(catalogue TEXT NOT NULL,entry TEXT NOT NULL,format TEXT NOT NULL,"
        "publication INTEGER NOT NULL UNIQUE REFERENCES publications(id),acquisition_uri TEXT NOT NULL DEFAULT '',"
        "media_type TEXT NOT NULL DEFAULT '',cover_uri TEXT NOT NULL DEFAULT '',PRIMARY KEY(catalogue,entry,format));"
        "PRAGMA user_version=2;");
    } else if (current != INTERMEDIATE_SCHEMA_VERSION && current != ALIASES_SCHEMA_VERSION &&
               current != FILE_OPERATION_SCHEMA_VERSION && current != SCHEMA_VERSION) {
      fail("Catalogue schema changed during migration");
    }

    transaction.commit();
  }

  if (!fresh && version < SCHEMA_VERSION) {
    Transaction transaction(db);
    const auto current = scalar(db, "PRAGMA user_version");

    if (current == INTERMEDIATE_SCHEMA_VERSION) {
      execute(db, "CREATE TABLE position_aliases(publication INTEGER NOT NULL REFERENCES publications(id),"
                  "path TEXT NOT NULL,PRIMARY KEY(publication,path)); PRAGMA user_version=3;");
    } else if (current != ALIASES_SCHEMA_VERSION && current != FILE_OPERATION_SCHEMA_VERSION &&
               current != SCHEMA_VERSION) {
      fail("Catalogue schema changed during alias migration");
    }

    transaction.commit();
  }

  if (!fresh && version < SCHEMA_VERSION) {
    Transaction transaction(db);
    const auto current = scalar(db, "PRAGMA user_version");
    if (current == ALIASES_SCHEMA_VERSION) {
      execute(db, "CREATE TABLE file_operations(slot INTEGER PRIMARY KEY CHECK(slot=1),publication INTEGER NOT NULL "
                  "REFERENCES publications(id),"
                  "old_path TEXT NOT NULL,new_path TEXT NOT NULL,file_token TEXT NOT NULL,size INTEGER NOT "
                  "NULL,modified INTEGER NOT NULL,"
                  "case_only INTEGER NOT NULL); PRAGMA user_version=4;");
    } else if (current != FILE_OPERATION_SCHEMA_VERSION && current != SCHEMA_VERSION) {
      fail("Catalogue schema changed during file-operation migration");
    }
    transaction.commit();
  }

  if (scalar(db, "PRAGMA user_version") == FILE_OPERATION_SCHEMA_VERSION) {
    Transaction transaction(db);
    execute(db, "ALTER TABLE file_operations ADD COLUMN kind TEXT NOT NULL DEFAULT 'rename';"
                "ALTER TABLE file_operations ADD COLUMN phase TEXT NOT NULL DEFAULT 'PREPARED';"
                "ALTER TABLE file_operations ADD COLUMN temp_path TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE file_operations ADD COLUMN temp_key TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE file_operations ADD COLUMN copy_token TEXT NOT NULL DEFAULT '';"
                "PRAGMA user_version=5;");
    transaction.commit();
  }

  if (scalar(db, "SELECT count(*) FROM saved_catalogues") > static_cast<std::int64_t>(limits.maxCatalogues)) {
    fail("Database exceeds configured saved catalogue limit");
  }

  if (scalar(db, "SELECT count(*) FROM opds_acquisitions") > static_cast<std::int64_t>(limits.maxAcquisitions) ||
      scalar(db, "SELECT COALESCE(SUM(l.size),0) FROM opds_acquisitions a "
                 "JOIN local_locations l ON l.publication=a.publication") >
        static_cast<std::int64_t>(limits.maxAcquisitionTotalBytes)) {
    fail("Database exceeds configured acquisition retention limit");
  }

  Statement identity(db, "SELECT identity FROM catalogue");

  if (!identity.step() || identity.text(0).size() != 32 || identity.step()) {
    fail("Invalid catalogue identity");
  }
  migrationLease.reset();
  if (scalar(db, "SELECT count(*) FROM file_operations") != 0) {
    ScanLease recoveryLease(impl_->scanLockPath, impl_->memoryGate);
    impl_->recoverFileOperation();
  }
}

LibraryStore::~LibraryStore() = default;

std::string LibraryStore::identity() const {
  Access access(impl_->active);
  Statement statement(impl_->db, "SELECT identity FROM catalogue");

  if (!statement.step()) {
    fail("Missing catalogue identity");
  }

  return statement.text(0);
}

std::vector<LibraryRoot> LibraryStore::roots() const {
  Access access(impl_->active);
  Statement statement(impl_->db, "SELECT path,complete,diagnostic FROM roots ORDER BY path LIMIT 65");
  std::vector<LibraryRoot> result;

  while (statement.step()) {
    if (result.size() >= impl_->limits.maxRoots) {
      limitExceeded("Root count exceeds configured limit");
    }

    result.push_back({textPath(statement.text(0, MAX_PATH_BYTES)), statement.number(1) != 0, statement.text(2)});
  }

  return result;
}

std::vector<LibraryCatalogue> LibraryStore::catalogues() const {
  Access access(impl_->active);
  Statement rows(impl_->db, "SELECT id,url,title FROM saved_catalogues ORDER BY id LIMIT 33");
  std::vector<LibraryCatalogue> result;

  while (rows.step()) {
    if (result.size() >= impl_->limits.maxCatalogues) {
      limitExceeded("Saved catalogue count exceeds configured limit");
    }

    result.push_back({static_cast<std::uint64_t>(rows.number(0)), rows.text(1, MAX_URL_BYTES), rows.text(2)});
  }

  return result;
}

std::uint64_t LibraryStore::saveCatalogue(const std::string &url, const std::string &title) {
  Access access(impl_->active);
  ScanLease lease(impl_->scanLockPath, impl_->memoryGate);
  impl_->recoverFileOperation();

  validateCatalogueUrl(url);
  validateText(title, MAX_FIELD_BYTES, false, "catalogue title");

  const auto displayTitle = title.empty() ? boundedText(url, MAX_FIELD_BYTES) : title;
  Transaction transaction(impl_->db);
  Statement previous(impl_->db, "SELECT id FROM saved_catalogues WHERE url=?");

  previous.bind(1, url);

  std::int64_t id{};

  if (previous.step()) {
    id = previous.number(0);

    if (previous.step()) {
      fail("Duplicate saved catalogue URL");
    }
  } else {
    if (scalar(impl_->db, "SELECT count(*) FROM saved_catalogues") >=
        static_cast<std::int64_t>(impl_->limits.maxCatalogues)) {
      limitExceeded("Saved catalogue count exceeds configured limit");
    }

    Statement insert(impl_->db, "INSERT INTO saved_catalogues(url,title) VALUES(?,?)");

    insert.bind(1, url);
    insert.bind(2, displayTitle);
    insert.step();
    id = sqlite3_last_insert_rowid(impl_->db);
  }

  Statement update(impl_->db, "UPDATE saved_catalogues SET title=? WHERE id=?");

  update.bind(1, displayTitle);
  update.bind(2, id);
  update.step();
  transaction.commit();

  return static_cast<std::uint64_t>(id);
}

bool LibraryStore::updateCatalogue(std::uint64_t id, const std::string &url, const std::string &title) {
  Access access(impl_->active);
  ScanLease lease(impl_->scanLockPath, impl_->memoryGate);
  impl_->recoverFileOperation();

  if (id == 0 || id > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
    fail("Invalid saved catalogue ID");
  }

  validateCatalogueUrl(url);
  validateText(title, MAX_FIELD_BYTES, false, "catalogue title");

  const auto displayTitle = title.empty() ? boundedText(url, MAX_FIELD_BYTES) : title;
  Transaction transaction(impl_->db);
  Statement update(impl_->db, "UPDATE saved_catalogues SET url=?,title=? WHERE id=?");

  update.bind(1, url);
  update.bind(2, displayTitle);
  update.bind(3, static_cast<std::int64_t>(id));
  update.step();

  const bool found = sqlite3_changes(impl_->db) != 0;

  transaction.commit();

  return found;
}

bool LibraryStore::removeCatalogue(std::uint64_t id) {
  Access access(impl_->active);
  ScanLease lease(impl_->scanLockPath, impl_->memoryGate);
  impl_->recoverFileOperation();

  if (id == 0 || id > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
    fail("Invalid saved catalogue ID");
  }

  Transaction transaction(impl_->db);
  Statement remove(impl_->db, "DELETE FROM saved_catalogues WHERE id=?");

  remove.bind(1, static_cast<std::int64_t>(id));
  remove.step();

  const bool found = sqlite3_changes(impl_->db) != 0;

  transaction.commit();

  return found;
}

std::optional<LibraryBook> LibraryStore::findAcquisition(const std::string &catalogueUrl, const std::string &entryId,
                                                         const std::string &format) const {
  Access access(impl_->active);

  validateAcquisitionKey(catalogueUrl, entryId, format);

  Statement row(impl_->db, "SELECT p.id,p.title,p.series,p.volume,p.language,p.format,p.embedded,p.diagnostic "
                           "FROM publications p JOIN opds_acquisitions a ON a.publication=p.id "
                           "WHERE a.catalogue=? AND a.entry=? AND a.format=?");

  row.bind(1, catalogueUrl);
  row.bind(2, entryId);
  row.bind(3, format);

  if (!row.step()) {
    return std::nullopt;
  }

  auto budget = impl_->limits.maxPageBytes;
  auto book = impl_->readBook(row, budget);

  if (row.step()) {
    fail("Duplicate OPDS acquisition identity");
  }

  return book;
}

std::optional<LibraryBook> LibraryStore::findByPath(const std::filesystem::path &path) const {
  Access access(impl_->active);
  std::error_code error;
  auto resolved = std::filesystem::absolute(path, error);

  if (error || resolved.empty()) {
    fail("Cannot resolve library book path");
  }

  auto canonical = std::filesystem::canonical(resolved, error);

  if (!error) {
    resolved = std::move(canonical);
  } else if (error == std::errc::no_such_file_or_directory) {
    resolved = resolved.lexically_normal();
  } else {
    fail("Cannot inspect library book path: " + error.message());
  }

  const auto key = pathKey(resolved);

  if (key.size() > MAX_PATH_BYTES) {
    limitExceeded("Library book path exceeds catalogue bounds");
  }

  Statement row(impl_->db, "SELECT p.id,p.title,p.series,p.volume,p.language,p.format,p.embedded,p.diagnostic "
                           "FROM publications p JOIN local_locations l ON l.publication=p.id WHERE l.path=?");

  row.bind(1, key);

  if (!row.step()) {
    return std::nullopt;
  }

  auto budget = impl_->limits.maxPageBytes;
  auto book = impl_->readBook(row, budget);

  if (row.step()) {
    fail("Duplicate library path identity");
  }

  return book;
}

void LibraryStore::relink(std::uint64_t id, const std::filesystem::path &expectedOldPath,
                          const std::filesystem::path &newPath) {
  Access access(impl_->active);
  ScanLease lease(impl_->scanLockPath, impl_->memoryGate);
  impl_->recoverFileOperation();

  if (id == 0 || id > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
      !expectedOldPath.is_absolute()) {
    fail("Invalid publication or previous path");
  }

  const auto oldKey = pathKey(expectedOldPath.lexically_normal());

  if (oldKey.size() > MAX_PATH_BYTES) {
    limitExceeded("Previous path exceeds catalogue bounds");
  }

  std::error_code error;
  const bool oldExists = std::filesystem::exists(expectedOldPath, error);

  if (error || oldExists) {
    fail("Previous file is still present or cannot be inspected");
  }

  const auto canonical = std::filesystem::canonical(newPath, error);

  if (error || canonical.empty() || !std::filesystem::is_regular_file(canonical, error) || error) {
    fail("Selected file is not an accessible regular file");
  }

  const auto key = pathKey(canonical);
  const auto size = std::filesystem::file_size(canonical, error);
  const auto modified = error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(canonical, error);

  if (error || key.size() > MAX_PATH_BYTES ||
      size > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max())) {
    fail("Selected file cannot be inspected or exceeds catalogue bounds");
  }

  const auto ticks = static_cast<std::int64_t>(modified.time_since_epoch().count());
  const auto publication = static_cast<std::int64_t>(id);
  Transaction transaction(impl_->db);
  Statement previous(impl_->db, "SELECT size,modified FROM local_locations WHERE publication=? AND path=?");

  previous.bind(1, publication);
  previous.bind(2, oldKey);

  if (!previous.step()) {
    fail("Publication or previous location changed");
  }

  if (previous.number(0) != static_cast<std::int64_t>(size) || previous.number(1) != ticks) {
    fail("Selected file size or modification time differs from the missing book");
  }

  impl_->replaceLocation(publication, expectedOldPath, canonical);

  // Detect changes during validation before the database commit. This narrows the race but
  // size and time still cannot prove that a user-selected file has identical content.
  error.clear();
  const auto finalSize = std::filesystem::file_size(canonical, error);
  const auto finalModified =
    error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(canonical, error);

  if (error || finalSize != size || finalModified != modified) {
    fail("Selected file changed while linking");
  }

  const bool oldReappeared = std::filesystem::exists(expectedOldPath, error);

  if (error || oldReappeared) {
    fail("Previous file reappeared while linking");
  }

  transaction.commit();
}

bool LibraryStore::hasPendingRelocation() const {
  Access access(impl_->active);
  return scalar(impl_->db, "SELECT count(*) FROM file_operations") != 0;
}

std::string LibraryStore::recoveryNotice() const {
  Access access(impl_->active);
  return impl_->recoveryNotice;
}

void LibraryStore::relocate(std::uint64_t id, const std::filesystem::path &expectedOldPath,
                            const std::filesystem::path &destination, std::stop_token stop) {
  Access access(impl_->active);
  if (impl_->inMemory)
    fail("Rename and Move require a persistent library state directory");
  ScanLease lease(impl_->scanLockPath, impl_->memoryGate);
  impl_->recoverFileOperation(stop);
  if (id == 0 || id > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
      !expectedOldPath.is_absolute() || expectedOldPath.lexically_normal() != expectedOldPath) {
    fail("Invalid publication or source path");
  }
  const auto target = detail::libraryMoveDestination(destination);
  const auto oldKey = pathKey(expectedOldPath);
  const auto newKey = pathKey(target);
  if (oldKey.size() > MAX_PATH_BYTES || newKey.size() > MAX_PATH_BYTES || expectedOldPath == target) {
    fail("Move path is unchanged or exceeds catalogue bounds");
  }

  detail::LibraryFileMove operation(expectedOldPath, target, true);
#ifndef _WIN32
  if (operation.crossVolume())
    fail("Identity-safe cross-volume moves are only supported on Windows");
#endif
  if (stop.stop_requested())
    fail("Book move cancelled before publication");
  std::filesystem::path temporary;
  if (operation.crossVolume()) {
    operation.requireUnnamedStream();
    Statement unique(impl_->db, "SELECT lower(hex(randomblob(16)))");
    if (!unique.step())
      fail("Cannot allocate a temporary copy name");
    temporary = target.parent_path() / (".reader-move-" + unique.text(0, 32) + ".tmp");
    if (pathKey(temporary).size() > MAX_PATH_BYTES)
      fail("Temporary copy path exceeds catalogue bounds");
  }
  std::error_code error;
  const auto size = std::filesystem::file_size(expectedOldPath, error);
  const auto modified =
    error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(expectedOldPath, error);
  if (error || size > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max()))
    fail("Cannot inspect source book version");
  const auto ticks = static_cast<std::int64_t>(modified.time_since_epoch().count());
  const auto publication = static_cast<std::int64_t>(id);
  {
    Transaction prepared(impl_->db);
    impl_->checkLocation(publication, oldKey, static_cast<std::int64_t>(size), ticks);
    Statement occupied(impl_->db, "SELECT publication FROM local_locations WHERE path=?");
    occupied.bind(1, newKey);
    if (occupied.step())
      fail("Destination path already belongs to a library publication");
    Statement aliases(impl_->db, "SELECT count(*) FROM position_aliases WHERE publication=? AND path<>?");
    aliases.bind(1, publication);
    aliases.bind(2, oldKey);
    if (!aliases.step() || aliases.number(0) >= static_cast<std::int64_t>(MAX_POSITION_ALIASES)) {
      limitExceeded("Position alias limit reached");
    }
    Statement journal(
      impl_->db, "INSERT INTO file_operations(slot,publication,old_path,new_path,file_token,size,modified,case_only) "
                 "VALUES(1,?,?,?,?,?,?,?)");
    journal.bind(1, publication);
    journal.bind(2, oldKey);
    journal.bind(3, newKey);
    journal.bind(4, operation.identity());
    journal.bind(5, static_cast<std::int64_t>(size));
    journal.bind(6, ticks);
    journal.bind(7, static_cast<std::int64_t>(detail::libraryCaseOnlyRename(expectedOldPath, target)));
    journal.step();
    if (operation.crossVolume()) {
      Statement copy(impl_->db, "UPDATE file_operations SET kind='copy',phase='PREPARED',temp_path=? WHERE slot=1");
      copy.bind(1, pathKey(temporary));
      copy.step();
    }
    prepared.commit();
  }

  if (operation.crossVolume()) {
#ifdef _WIN32
    std::unique_ptr<detail::LibraryFileMove> copy;
    bool published = false;
    try {
      copy = detail::LibraryFileMove::createTemporary(temporary);
      {
        Transaction copying(impl_->db);
        Statement own(impl_->db, "UPDATE file_operations SET phase='COPYING',temp_key=? WHERE slot=1");
        own.bind(1, copy->fileKey());
        own.step();
        copying.commit();
      }
      operation.copyTo(*copy, stop);
      if (!operation.sameBytes(*copy, stop))
        fail("Copied book differs from source; original was preserved");
      {
        Transaction verified(impl_->db);
        Statement record(impl_->db, "UPDATE file_operations SET phase='VERIFIED',copy_token=? WHERE slot=1");
        record.bind(1, copy->identity());
        record.step();
        verified.commit();
      }
      if (stop.stop_requested())
        fail("Book move cancelled before publication");
      copy->publishTo(target);
      published = true;
      {
        Transaction catalogue(impl_->db);
        impl_->checkLocation(publication, oldKey, static_cast<std::int64_t>(size), ticks);
        impl_->replaceLocation(publication, expectedOldPath, target);
        execute(impl_->db, "UPDATE file_operations SET phase='CLEANUP' WHERE slot=1");
        catalogue.commit();
      }
      // Both original and verified copy remain held. After this commit cancellation
      // means finishing bounded cleanup, never rolling the catalogue back.
      operation.eraseOwned(operation.fileKey());
      impl_->clearFileOperation();
      return;
    } catch (...) {
      if (!published && (!copy || !copy->hasMoved())) {
        if (detail::libraryFileIdentity(expectedOldPath) != std::optional(operation.identity()))
          throw;
        if (copy)
          copy->eraseOwned(copy->fileKey(), false);
        else if (detail::libraryFileKey(temporary))
          throw;
        impl_->clearFileOperation();
      }
      throw;
    }
#else
    fail("Identity-safe cross-volume moves are only supported on Windows");
#endif
  }

  try {
    operation.perform();
  } catch (...) {
    if (!operation.hasMoved()) {
      Transaction aborted(impl_->db);
      execute(impl_->db, "DELETE FROM file_operations WHERE slot=1");
      aborted.commit();
    }
    throw;
  }

  Transaction completed(impl_->db);
  impl_->checkLocation(publication, oldKey, static_cast<std::int64_t>(size), ticks);
  impl_->replaceLocation(publication, expectedOldPath, target);
  execute(impl_->db, "DELETE FROM file_operations WHERE slot=1");
  completed.commit();
}

std::uint64_t LibraryStore::importAcquisition(const std::filesystem::path &path, const BookMetadata &metadata,
                                              const LibrarySource &source) {
  Access access(impl_->active);
  ScanLease lease(impl_->scanLockPath, impl_->memoryGate);
  impl_->recoverFileOperation();

  if (source.kind != "opds") {
    fail("Acquisition source must be OPDS");
  }

  validateAcquisitionKey(source.uri, source.id, metadata.format);
  validateAcquisitionMetadata(metadata, impl_->limits.metadata);

  for (const auto *url : {&source.acquisitionUri, &source.coverUri}) {
    if (!url->empty()) {
      validateCatalogueUrl(*url);
    }
  }

  if (source.mediaType.size() > MAX_MEDIA_TYPE_BYTES || !std::ranges::all_of(source.mediaType, [](unsigned char value) {
        return value >= 0x20 && value <= 0x7e;
      })) {
    fail("Acquisition MIME type must be bounded printable ASCII");
  }

  std::error_code error;
  const auto absolute = std::filesystem::absolute(path, error);
  const auto canonical = error ? std::filesystem::path{} : std::filesystem::canonical(absolute, error);

  if (error || canonical.empty() || !std::filesystem::is_regular_file(canonical, error) || error) {
    fail("Acquisition is not an accessible completed regular file");
  }

  const auto key = pathKey(canonical);

  if (key.size() > MAX_PATH_BYTES) {
    limitExceeded("Acquisition path exceeds catalogue bounds");
  }

  const auto size = std::filesystem::file_size(canonical, error);
  const auto modified = error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(canonical, error);

  if (error || size == 0 || size > impl_->limits.maxAcquisitionBytes) {
    fail("Acquisition file is unreadable, empty or exceeds its byte limit");
  }

  const auto ticks = static_cast<std::int64_t>(modified.time_since_epoch().count());
  Transaction transaction(impl_->db);
  Statement previous(impl_->db, "SELECT publication FROM opds_acquisitions WHERE catalogue=? AND entry=? AND format=?");

  previous.bind(1, source.uri);
  previous.bind(2, source.id);
  previous.bind(3, metadata.format);

  std::int64_t publication{};

  if (previous.step()) {
    publication = previous.number(0);

    if (previous.step()) {
      fail("Duplicate OPDS acquisition identity");
    }
  }

  Statement occupied(impl_->db, "SELECT publication FROM local_locations WHERE path=?");

  occupied.bind(1, key);

  if (occupied.step()) {
    if (occupied.number(0) != publication) {
      fail("Acquisition path already belongs to another publication");
    }

    if (occupied.step()) {
      fail("Duplicate acquisition path identity");
    }
  }

  const auto retainedCount = scalar(impl_->db, "SELECT count(*) FROM opds_acquisitions");
  const auto retainedBytes = scalar(
    impl_->db,
    "SELECT COALESCE(SUM(l.size),0) FROM opds_acquisitions a JOIN local_locations l ON l.publication=a.publication");
  std::int64_t previousBytes{};

  if (publication != 0) {
    Statement location(impl_->db, "SELECT size FROM local_locations WHERE publication=?");

    location.bind(1, publication);

    if (!location.step() || location.number(0) < 0) {
      fail("Missing or invalid acquisition location");
    }

    previousBytes = location.number(0);

    if (location.step()) {
      fail("Duplicate acquisition location");
    }
  }

  if ((publication == 0 && retainedCount >= static_cast<std::int64_t>(impl_->limits.maxAcquisitions)) ||
      retainedCount < 0 || retainedBytes < previousBytes ||
      static_cast<std::uintmax_t>(retainedBytes - previousBytes) > impl_->limits.maxAcquisitionTotalBytes ||
      size > impl_->limits.maxAcquisitionTotalBytes - static_cast<std::uintmax_t>(retainedBytes - previousBytes)) {
    limitExceeded("Retained acquisition count or byte limit reached");
  }

  if (publication == 0) {
    if (scalar(impl_->db, "SELECT count(*) FROM publications") >= static_cast<std::int64_t>(impl_->limits.maxEntries)) {
      limitExceeded("Library publication limit reached");
    }

    execute(impl_->db, "INSERT INTO publications DEFAULT VALUES");
    publication = sqlite3_last_insert_rowid(impl_->db);

    Statement add(impl_->db, "INSERT INTO opds_acquisitions(catalogue,entry,format,publication) VALUES(?,?,?,?)");

    add.bind(1, source.uri);
    add.bind(2, source.id);
    add.bind(3, metadata.format);
    add.bind(4, publication);
    add.step();
  }

  Statement acquisition(impl_->db,
                        "UPDATE opds_acquisitions SET acquisition_uri=?,media_type=?,cover_uri=? WHERE publication=?");

  acquisition.bind(1, source.acquisitionUri);
  acquisition.bind(2, source.mediaType);
  acquisition.bind(3, source.coverUri);
  acquisition.bind(4, publication);
  acquisition.step();
  impl_->writeMetadata(publication, metadata, key);

  Statement removeLocation(impl_->db, "DELETE FROM local_locations WHERE publication=?");

  removeLocation.bind(1, publication);
  removeLocation.step();

  Statement location(impl_->db, "INSERT INTO local_locations(path,publication,root,available,size,modified,seen,retry) "
                                "VALUES(?,?,NULL,1,?,?,0,0)");

  location.bind(1, key);
  location.bind(2, publication);
  location.bind(3, static_cast<std::int64_t>(size));
  location.bind(4, ticks);
  location.step();

  Statement removeOrigins(impl_->db, "DELETE FROM source_origins WHERE publication=? AND kind IN ('local','opds')");

  removeOrigins.bind(1, publication);
  removeOrigins.step();

  Statement local(impl_->db, "INSERT INTO source_origins(publication,kind,id,uri) VALUES(?,'local',?,?)");

  local.bind(1, publication);
  local.bind(2, key);
  local.bind(3, key);
  local.step();

  Statement remote(impl_->db, "INSERT INTO source_origins(publication,kind,id,uri) VALUES(?,'opds',?,?)");

  remote.bind(1, publication);
  remote.bind(2, source.id);
  remote.bind(3, source.uri);
  remote.step();
  transaction.commit();

  // Return only a scalar after durable commit: failure cannot arise from building a result page.
  return static_cast<std::uint64_t>(publication);
}

LibraryPage LibraryStore::query(const LibraryQuery &query) const {
  Access access(impl_->active);

  if (query.text.size() > 512 || query.offset > 100000 || query.limit == 0 || query.limit > 200) {
    fail("Invalid catalogue query bounds");
  }

  const char *order = nullptr;

  switch (query.sort) {
  case LibrarySort::TITLE:
    order = "p.title_sort,p.id";
    break;
  case LibrarySort::AUTHOR:
    order = "p.author_sort,p.id";
    break;
  case LibrarySort::FORMAT:
    order = "p.format_sort,p.id";
    break;
  case LibrarySort::RECENT:
    order = "p.id DESC";
    break;
  default:
    fail("Invalid catalogue sort");
  }

  const auto needle = fold(query.text);
  const std::string filter =
    " FROM publications p WHERE instr(p.search,?)>0 AND (? OR EXISTS(SELECT 1 FROM "
    "local_locations l WHERE l.publication=p.id AND l.available=1)) AND (? OR EXISTS(SELECT 1 FROM "
    "opds_acquisitions a WHERE a.publication=p.id))";
  Statement count(impl_->db, ("SELECT count(*)" + filter).c_str());

  count.bind(1, needle);
  count.bind(2, static_cast<std::int64_t>(query.includeMissing));
  count.bind(3, static_cast<std::int64_t>(!query.downloadedOnly));
  count.step();

  LibraryPage result;
  auto budget = impl_->limits.maxPageBytes;

  result.total = static_cast<std::size_t>(count.number(0));

  Statement books(impl_->db, ("SELECT p.id,p.title,p.series,p.volume,p.language,p.format,p.embedded,p.diagnostic" +
                              filter + " ORDER BY " + order + " LIMIT ? OFFSET ?")
                               .c_str());

  books.bind(1, needle);
  books.bind(2, static_cast<std::int64_t>(query.includeMissing));
  books.bind(3, static_cast<std::int64_t>(!query.downloadedOnly));
  books.bind(4, static_cast<std::int64_t>(query.limit));
  books.bind(5, static_cast<std::int64_t>(query.offset));

  while (books.step()) {
    result.books.push_back(impl_->readBook(books, budget));
  }

  return result;
}

LibraryScanProgress LibraryStore::scan(const std::filesystem::path &root, std::stop_token stop,
                                       std::function<void(const LibraryScanProgress &)> progress) {
  Access access(impl_->active);
  ScanLease lease(impl_->scanLockPath, impl_->memoryGate);
  impl_->recoverFileOperation();
  LibraryScanProgress result;
  std::error_code error;
  const auto absolute = std::filesystem::absolute(root, error);

  if (error || absolute.empty()) {
    result.errors = 1;
    result.message = "Cannot resolve absolute library root: " + error.message();

    return result;
  }

  auto resolved = std::filesystem::weakly_canonical(absolute, error);
  const bool rootResolved = !error && !resolved.empty();

#ifdef _WIN32
  if (error == std::errc::permission_denied) {
    std::error_code statusError;
    const auto isParentComponent = [](const auto &component) {
      return component == std::filesystem::path("..");
    };
    const bool hasParentComponent =
      std::ranges::any_of(root, isParentComponent) || std::ranges::any_of(absolute, isParentComponent);

    // Some providers deny canonicalization through an ancestor while allowing the explicit
    // directory to be read. Admit only that confirmed directory; traversal errors still
    // prevent missing-file marking, and overlap checks retain the native path comparison.
    if (!hasParentComponent && std::filesystem::is_directory(absolute, statusError) && !statusError) {
      resolved = absolute;
      error.clear();
    }
  }
#endif

  if (error || resolved.empty()) {
    result.errors = 1;
    result.message = "Cannot resolve library root: " + error.message();

    return result;
  }

  // Normalize only after native canonical resolution. Collapsing symlink/.. earlier
  // can select another directory; the Windows permission fallback rejects .. entirely.
  resolved = resolved.lexically_normal();

  const auto rootKey = pathKey(resolved);
  Statement existingRoots(impl_->db, "SELECT path,resolved FROM roots LIMIT 65");
  std::size_t rootCount{};
  bool knownRoot = false;

  while (existingRoots.step()) {
    if (++rootCount > impl_->limits.maxRoots) {
      limitExceeded("Root count exceeds configured limit");
    }

    const auto other = existingRoots.text(0, MAX_PATH_BYTES);

    knownRoot = knownRoot || other == rootKey;

    if (other != rootKey) {
      bool overlapping = overlaps(rootKey, other);

#ifdef _WIN32
      overlapping =
        overlapping || windowsRootsOverlap(resolved, textPath(other), rootResolved && existingRoots.number(1) != 0);
#endif

      if (overlapping) {
        fail("Overlapping library roots are not supported");
      }
    }
  }

  if (!knownRoot && rootCount >= impl_->limits.maxRoots) {
    limitExceeded("Root count exceeds configured limit");
  }

  if (rootKey.size() > MAX_PATH_BYTES) {
    limitExceeded("Root path exceeds byte limit");
  }

  if (!std::filesystem::is_directory(resolved, error) || error) {
    result.errors = 1;
    result.message = "Library root is unavailable";

    Statement update(impl_->db, "UPDATE roots SET complete=0,diagnostic=? WHERE path=?");

    update.bind(1, result.message);
    update.bind(2, rootKey);
    update.step();

    if (progress) {
      progress(result);
    }

    return result;
  }

  {
    Statement start(impl_->db,
                    "INSERT INTO roots(path,generation,resolved) VALUES(?,1,?) ON CONFLICT(path) DO UPDATE "
                    "SET complete=0,diagnostic='Scan incomplete',generation=generation+1,resolved=excluded.resolved");

    start.bind(1, rootKey);
    start.bind(2, static_cast<std::int64_t>(rootResolved));
    start.step();
  }

  std::int64_t generation{};

  {
    Statement generationQuery(impl_->db, "SELECT generation FROM roots WHERE path=?");

    generationQuery.bind(1, rootKey);
    generationQuery.step();
    generation = generationQuery.number(0);
  }
  bool walkFailed = false;
  const auto recordError = [&result, &walkFailed](std::string message) {
    walkFailed = true;
    ++result.errors;
    result.message = boundedText(std::move(message), MAX_FIELD_BYTES);
  };

  if (progress) {
    progress(result);
  }

  std::filesystem::recursive_directory_iterator iterator(resolved, std::filesystem::directory_options::none, error);
  const std::filesystem::recursive_directory_iterator end;
  bool limited = false;
  auto publicationCount = static_cast<std::size_t>(scalar(impl_->db, "SELECT count(*) FROM publications"));

  if (error) {
    recordError("Cannot enumerate root: " + error.message());
  }

  while (!error && iterator != end) {
    if (stop.stop_requested()) {
      result.cancelled = true;
      result.message = "Library scan cancelled";

      break;
    }

    if (result.visited >= impl_->limits.maxFiles) {
      limited = true;
      result.message = "Library traversal entry limit reached";

      break;
    }

    ++result.visited;

    const auto entry = *iterator;
    const auto status = entry.symlink_status(error);

    if (error) {
      recordError("Cannot inspect entry: " + error.message());
      error.clear();
      iterator.disable_recursion_pending();
    } else if (std::filesystem::is_symlink(status)) {
      iterator.disable_recursion_pending();
    } else if (std::filesystem::is_directory(status)) {
      if (static_cast<unsigned>(iterator.depth()) >= impl_->limits.maxDepth) {
        iterator.disable_recursion_pending();
        limited = true;
        result.message = "Library traversal depth limit reached";
      }
    } else if (std::filesystem::is_regular_file(status) && isLibraryBookPath(entry.path())) {
      impl_->observeFile(entry, rootKey, generation, stop, result, limited, walkFailed, publicationCount);

      if (result.cancelled) {
        break;
      }
    }

    if (progress && result.visited % PROGRESS_INTERVAL == 0) {
      progress(result);
    }

    iterator.increment(error);

    if (error) {
      recordError("Cannot traverse library: " + error.message());
    }
  }

  if (stop.stop_requested()) {
    result.cancelled = true;
    result.message = "Library scan cancelled";
  }

  result.complete = !result.cancelled && !limited && !walkFailed && !error;

  {
    Transaction transaction(impl_->db);

    if (result.complete) {
      Statement missing(impl_->db, "UPDATE local_locations SET available=0 WHERE root=? AND seen<>?");

      missing.bind(1, rootKey);
      missing.bind(2, generation);
      missing.step();
      result.message = "Library scan complete";
    }

    Statement finish(impl_->db, "UPDATE roots SET complete=?,diagnostic=? WHERE path=?");

    finish.bind(1, static_cast<std::int64_t>(result.complete));
    finish.bind(2, result.complete ? std::string{} : result.message);
    finish.bind(3, rootKey);
    finish.step();
    transaction.commit();
  }

  if (progress) {
    progress(result);
  }

  return result;
}
} // namespace reader
