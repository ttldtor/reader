// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/comic.hpp"
#include "rar_archive.hpp"
#include "seven_zip_archive.hpp"
#include "source_probe.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <miniz.h>
#include <set>
#include <utility>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif

namespace reader {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t IO_CHUNK_BYTES = 64 * 1024;
constexpr std::uint64_t FNV_OFFSET = 14695981039346656037ULL;
constexpr std::uint64_t FNV_PRIME = 1099511628211ULL;

[[noreturn]] void fail(ErrorCode code, std::string message) {
  throw ReaderError(code, std::move(message));
}

std::string utf8(const fs::path &path) {
  const auto text = path.generic_u8string();

  return {reinterpret_cast<const char *>(text.data()), text.size()};
}

bool validUtf8(std::string_view text) {
  for (std::size_t index = 0; index < text.size();) {
    const auto first = static_cast<unsigned char>(text[index++]);

    if (first < 0x80)
      continue;

    unsigned rest{};
    std::uint32_t value{}, minimum{};

    if (first >= 0xc2 && first <= 0xdf) {
      rest = 1;
      value = first & 0x1f;
      minimum = 0x80;
    } else if (first >= 0xe0 && first <= 0xef) {
      rest = 2;
      value = first & 0x0f;
      minimum = 0x800;
    } else if (first >= 0xf0 && first <= 0xf4) {
      rest = 3;
      value = first & 7;
      minimum = 0x10000;
    } else {
      return false;
    }

    if (rest > text.size() - index)
      return false;

    for (unsigned part = 0; part < rest; ++part) {
      const auto next = static_cast<unsigned char>(text[index++]);

      if ((next & 0xc0) != 0x80)
        return false;

      value = (value << 6) | (next & 0x3f);
    }

    if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff))
      return false;
  }

  return true;
}

char asciiLower(char value) {
  return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

std::string folded(std::string_view text) {
  std::string result(text);

  std::ranges::transform(result, result.begin(), asciiLower);

  return result;
}

std::string memberId(std::string value, bool directory = false) {
  std::ranges::replace(value, '\\', '/');

  if (directory && !value.empty() && value.back() == '/')
    value.pop_back();

  if (value.empty() || value.front() == '/' || !validUtf8(value))
    fail(ErrorCode::INVALID_DOCUMENT, "Comic member must have a relative UTF-8 name");

  for (const auto ch : value) {
    const auto byte = static_cast<unsigned char>(ch);

    if (byte < 32 || byte == 127 || ch == ':')
      fail(ErrorCode::INVALID_DOCUMENT, "Comic member name contains an unsafe character");
  }

  std::string_view remaining(value);

  for (;;) {
    const auto separator = remaining.find('/');
    const auto component = remaining.substr(0, separator);

    if (component.empty() || component == "." || component == ".." || component.back() == ' ' ||
        component.back() == '.') {
      fail(ErrorCode::INVALID_DOCUMENT, "Comic member path is unsafe or ambiguous");
    }

    if (separator == std::string_view::npos)
      break;

    remaining.remove_prefix(separator + 1);
  }

  return value;
}

bool pageSuffix(std::string_view name) {
  const auto dot = name.rfind('.');
  const auto extension = folded(name.substr(dot == std::string_view::npos ? name.size() : dot));

  return extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".gif" ||
         extension == ".bmp";
}

bool naturalLess(std::string_view left, std::string_view right) {
  std::size_t a{}, b{};

  while (a < left.size() && b < right.size()) {
    const auto digit = [](char ch) {
      return ch >= '0' && ch <= '9';
    };

    if (digit(left[a]) && digit(right[b])) {
      const auto startA = a, startB = b;

      while (a < left.size() && digit(left[a]))
        ++a;

      while (b < right.size() && digit(right[b]))
        ++b;

      auto significantA = startA, significantB = startB;

      while (significantA < a && left[significantA] == '0')
        ++significantA;

      while (significantB < b && right[significantB] == '0')
        ++significantB;

      const auto numberA = left.substr(significantA, a - significantA);
      const auto numberB = right.substr(significantB, b - significantB);

      if (numberA.size() != numberB.size())
        return numberA.size() < numberB.size();

      if (numberA != numberB)
        return numberA < numberB;

      if (a - startA != b - startB)
        return a - startA < b - startB;

      continue;
    }

    const auto charA = static_cast<unsigned char>(asciiLower(left[a]));
    const auto charB = static_cast<unsigned char>(asciiLower(right[b]));

    if (charA != charB)
      return charA < charB;

    ++a;
    ++b;
  }

  if (a != left.size() || b != right.size())
    return a == left.size();

  return left < right;
}

bool reparse(const fs::path &path) {
#ifdef _WIN32
  const auto attributes = GetFileAttributesW(path.c_str());

  if (attributes == INVALID_FILE_ATTRIBUTES)
    fail(ErrorCode::IO_ERROR, "Cannot inspect comic file attributes");

  return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
  return fs::is_symlink(fs::symlink_status(path));
#endif
}

struct Stamp {
  std::uintmax_t bytes{};
  fs::file_time_type modified;

  bool operator==(const Stamp &) const = default;
};

Stamp stamp(const fs::path &path) {
  if (reparse(path) || !fs::is_regular_file(fs::symlink_status(path)))
    fail(ErrorCode::IO_ERROR, "Comic page/archive is not an ordinary file");

  return {fs::file_size(path), fs::last_write_time(path)};
}

void cancelled(std::stop_token stop) {
  if (stop.stop_requested())
    fail(ErrorCode::IO_ERROR, "Comic page read cancelled");
}

void charge(std::size_t &used, std::size_t amount, std::size_t maximum) {
  if (amount > maximum - std::min(used, maximum))
    fail(ErrorCode::LIMIT_EXCEEDED, "Comic metadata exceeds the configured index limit");

  used += amount;
}

void hash(std::uint64_t &value, std::string_view text) {
  for (const auto ch : text)
    value = (value ^ static_cast<unsigned char>(ch)) * FNV_PRIME;

  value = (value ^ 0xff) * FNV_PRIME;
}

struct alignas(std::max_align_t) Allocation {
  std::size_t bytes;
};

struct ZipIo {
  std::ifstream stream;
  std::uintmax_t fileBytes{};
  std::size_t allocated{}, limit{};
  bool exceeded{}, noMemory{}, ioFailed{}, stopped{};
  std::stop_token stop;

  static void *allocate(void *opaque, std::size_t count, std::size_t size) noexcept {
    auto &state = *static_cast<ZipIo *>(opaque);

    if (size && count > std::numeric_limits<std::size_t>::max() / size) {
      state.exceeded = true;

      return nullptr;
    }

    const auto bytes = count * size;

    if (bytes > state.limit - std::min(state.allocated, state.limit) ||
        bytes > std::numeric_limits<std::size_t>::max() - sizeof(Allocation)) {
      state.exceeded = true;

      return nullptr;
    }

    auto *allocation = static_cast<Allocation *>(std::malloc(sizeof(Allocation) + bytes));

    if (!allocation) {
      state.noMemory = true;

      return nullptr;
    }

    allocation->bytes = bytes;
    state.allocated += bytes;

    return allocation + 1;
  }

  static void free(void *opaque, void *address) noexcept {
    if (!address)
      return;

    auto &state = *static_cast<ZipIo *>(opaque);
    auto *allocation = static_cast<Allocation *>(address) - 1;

    state.allocated -= allocation->bytes;
    std::free(allocation);
  }

  static void *reallocate(void *opaque, void *address, std::size_t count, std::size_t size) noexcept {
    if (!address)
      return allocate(opaque, count, size);

    auto *old = static_cast<Allocation *>(address) - 1;
    const auto oldBytes = old->bytes;
    auto &state = *static_cast<ZipIo *>(opaque);

    // Replacement keeps both buffers live briefly. Charge that actual overlap.
    auto *replacement = allocate(opaque, count, size);

    if (!replacement)
      return nullptr;

    std::memcpy(replacement, address, std::min(oldBytes, count * size));
    free(&state, address);

    return replacement;
  }

  static std::size_t read(void *opaque, mz_uint64 offset, void *buffer, std::size_t bytes) noexcept {
    auto &state = *static_cast<ZipIo *>(opaque);

    if (offset > state.fileBytes || bytes > state.fileBytes - offset ||
        offset > static_cast<mz_uint64>(std::numeric_limits<std::streamoff>::max())) {
      state.ioFailed = true;

      return 0;
    }

    try {
      state.stream.clear();
      state.stream.seekg(static_cast<std::streamoff>(offset));

      if (!state.stream) {
        state.ioFailed = true;

        return 0;
      }

      std::size_t done{};

      while (done < bytes) {
        if (state.stop.stop_requested()) {
          state.stopped = true;

          return done;
        }

        const auto amount = std::min(IO_CHUNK_BYTES, bytes - done);

        state.stream.read(static_cast<char *>(buffer) + done, static_cast<std::streamsize>(amount));
        done += static_cast<std::size_t>(state.stream.gcount());

        if (!state.stream) {
          state.ioFailed = true;

          return done;
        }
      }

      return done;
    } catch (...) {
      state.ioFailed = true;

      return 0;
    }
  }
};

class ZipReader {
public:
  ZipReader(const fs::path &path, const Stamp &expected, ComicLimits limits, std::stop_token stop = {}) {
    cancelled(stop);

    if (stamp(path) != expected)
      fail(ErrorCode::IO_ERROR, "Comic archive changed since indexing");

    io_.stream.open(path, std::ios::binary);
    io_.fileBytes = expected.bytes;
    io_.limit = limits.maxIndexBytes;
    io_.stop = stop;
    archive_.m_pAlloc = ZipIo::allocate;
    archive_.m_pFree = ZipIo::free;
    archive_.m_pRealloc = ZipIo::reallocate;
    archive_.m_pAlloc_opaque = &io_;
    archive_.m_pRead = ZipIo::read;
    archive_.m_pIO_opaque = &io_;

    if (!io_.stream)
      fail(ErrorCode::IO_ERROR, "Cannot open comic archive");

    if (!mz_zip_reader_init(&archive_, expected.bytes, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY)) {
      mz_zip_reader_end(&archive_);
      error("Invalid comic ZIP directory");
    }

    opened_ = true;
  }

  ~ZipReader() {
    if (opened_)
      mz_zip_reader_end(&archive_);
  }

  ZipReader(const ZipReader &) = delete;
  ZipReader &operator=(const ZipReader &) = delete;

  mz_zip_archive *get() {
    return &archive_;
  }

  void checkMetadata(std::size_t outsideBytes) const {
    if (outsideBytes > io_.limit - std::min(io_.allocated, io_.limit))
      fail(ErrorCode::LIMIT_EXCEEDED, "Comic metadata exceeds the configured index limit");
  }

  [[noreturn]] void error(std::string message) const {
    if (io_.stopped)
      fail(ErrorCode::IO_ERROR, "Comic page read cancelled");

    if (io_.exceeded)
      fail(ErrorCode::LIMIT_EXCEEDED, "Comic ZIP metadata exceeds the configured index limit");

    if (io_.noMemory)
      throw std::bad_alloc{};

    if (io_.ioFailed)
      fail(ErrorCode::IO_ERROR, "Comic archive read failed");

    fail(ErrorCode::INVALID_DOCUMENT, std::move(message));
  }

private:
  ZipIo io_;
  mz_zip_archive archive_{};
  bool opened_{};
};

struct Location {
  mz_uint archiveIndex{};
  std::uint32_t crc{};
  fs::path file;
  Stamp fileStamp;
  std::size_t rarIndex{};
};

struct Entry {
  ComicPageInfo info;
  Location location;
};

// Includes temporary sort storage, descriptor/location vectors and duplicate-key nodes.
constexpr std::size_t INDEX_ENTRY_CHARGE =
  2 * sizeof(Entry) + sizeof(ComicPageInfo) + sizeof(Location) + 3 * sizeof(std::string) + 8 * sizeof(void *);

class IndexedComic final : public ComicSource {
public:
  IndexedComic(fs::path path, ComicKind kind, ComicLimits limits)
      : path_(std::move(path)), title_(utf8(path_.filename())), kind_(kind), limits_(limits) {
    std::vector<Entry> entries;

    if (kind != ComicKind::DIRECTORY) {
      archiveStamp_ = stamp(path_);

      if (archiveStamp_.bytes > limits_.maxArchiveBytes)
        fail(ErrorCode::LIMIT_EXCEEDED, "Comic archive exceeds the configured file limit");

      if (kind == ComicKind::CBR) {
        indexRar(entries);
      } else if (kind == ComicKind::CB7) {
        indexSevenZip(entries);
      } else {
        indexArchive(entries);
      }
    } else {
      indexFolder(entries);
    }

    if (entries.empty())
      fail(ErrorCode::INVALID_DOCUMENT, "Comic source contains no supported raster pages");

    std::ranges::sort(entries, [](const Entry &left, const Entry &right) {
      return naturalLess(left.info.id, right.info.id);
    });

    pages_.reserve(entries.size());
    locations_.reserve(entries.size());

    for (auto &entry : entries) {
      hash(fingerprint_, entry.info.id);
      hash(fingerprint_, std::to_string(entry.info.encodedBytes));
      hash(fingerprint_, std::to_string(entry.location.fileStamp.modified.time_since_epoch().count()));
      hash(fingerprint_, std::to_string(entry.location.crc));
      pages_.push_back(std::move(entry.info));
      locations_.push_back(std::move(entry.location));
    }
  }

  const fs::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  ComicKind kind() const noexcept override {
    return kind_;
  }

  std::span<const ComicPageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return fingerprint_;
  }

  std::vector<std::uint8_t> readPage(std::size_t index, std::stop_token stop) const override {
    try {
      cancelled(stop);

      if (index >= pages_.size())
        fail(ErrorCode::INVALID_DOCUMENT, "Comic page index is out of range");

      const auto &page = pages_[index];
      const auto &location = locations_[index];

      if (kind_ == ComicKind::CBZ) {
        ZipReader zip(path_, archiveStamp_, limits_, stop);
        mz_zip_archive_file_stat stat{};

        if (!mz_zip_reader_file_stat(zip.get(), location.archiveIndex, &stat))
          zip.error("Cannot inspect indexed comic page");

        if (stat.m_uncomp_size != page.encodedBytes || stat.m_crc32 != location.crc)
          fail(ErrorCode::IO_ERROR, "Comic archive index changed");

        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(page.encodedBytes));

        if (!mz_zip_reader_extract_to_mem(zip.get(), location.archiveIndex, bytes.data(), bytes.size(), 0))
          zip.error("Comic page is corrupt or has an invalid CRC");

        cancelled(stop);

        if (stamp(path_) != archiveStamp_)
          fail(ErrorCode::IO_ERROR, "Comic archive changed during page read");

        return bytes;
      }

      if (kind_ == ComicKind::CBR || kind_ == ComicKind::CB7) {
        if (stamp(path_) != archiveStamp_) {
          fail(ErrorCode::IO_ERROR, "Comic archive changed since indexing");
        }

        auto bytes = kind_ == ComicKind::CBR
                       ? formats::readRarPage(path_, location.rarIndex, page.id, page.encodedBytes, limits_, stop)
                       : formats::readSevenZipPage(path_, location.rarIndex, page.id, page.encodedBytes, limits_, stop);

        if (stamp(path_) != archiveStamp_) {
          fail(ErrorCode::IO_ERROR, "Comic archive changed during page read");
        }

        return bytes;
      }

      return readFolderPage(index, stop);
    } catch (const fs::filesystem_error &) {
      fail(ErrorCode::IO_ERROR, "Cannot read comic page filesystem metadata");
    }
  }

private:
  void indexRar(std::vector<Entry> &entries) {
    auto archive = formats::inspectRar(path_, limits_);
    std::size_t metadata = archive.metadataBytes;
    std::set<std::string> identities;

    for (std::size_t index = 0; index < archive.members.size(); ++index) {
      auto &member = archive.members[index];

      charge(metadata, INDEX_ENTRY_CHARGE, limits_.maxIndexBytes);
      charge(metadata, member.name.size(), limits_.maxIndexBytes);
      charge(metadata, member.name.size(), limits_.maxIndexBytes);
      charge(metadata, member.name.size(), limits_.maxIndexBytes);

      const auto id = memberId(std::move(member.name), member.directory);

      if (!identities.insert(folded(id)).second) {
        fail(ErrorCode::INVALID_DOCUMENT, "Comic archive contains duplicate or case-ambiguous member names");
      }

      if (member.directory || !pageSuffix(id)) {
        continue;
      }

      if (member.bytes == 0 || member.bytes > limits_.maxPageBytes ||
          member.bytes > std::numeric_limits<std::size_t>::max()) {
        fail(ErrorCode::LIMIT_EXCEEDED, "Comic page exceeds the configured encoded byte limit");
      }

      entries.push_back({{id, member.bytes}, {0, member.crc, {}, {}, index}});
    }

    if (stamp(path_) != archiveStamp_) {
      fail(ErrorCode::IO_ERROR, "Comic archive changed during indexing");
    }
  }

  void indexSevenZip(std::vector<Entry> &entries) {
    auto archive = formats::inspectSevenZip(path_, limits_);
    std::size_t metadata = archive.metadataBytes;
    std::set<std::string> identities;

    for (std::size_t index = 0; index < archive.members.size(); ++index) {
      auto &member = archive.members[index];

      charge(metadata, INDEX_ENTRY_CHARGE, limits_.maxIndexBytes);
      charge(metadata, member.name.size(), limits_.maxIndexBytes);
      charge(metadata, member.name.size(), limits_.maxIndexBytes);
      charge(metadata, member.name.size(), limits_.maxIndexBytes);

      const auto id = memberId(std::move(member.name), member.directory);

      if (!identities.insert(folded(id)).second) {
        fail(ErrorCode::INVALID_DOCUMENT, "Comic archive contains duplicate or case-ambiguous member names");
      }

      if (member.directory || !pageSuffix(id)) {
        continue;
      }

      if (member.bytes == 0 || member.bytes > limits_.maxPageBytes ||
          member.bytes > std::numeric_limits<std::size_t>::max()) {
        fail(ErrorCode::LIMIT_EXCEEDED, "Comic page exceeds the configured encoded byte limit");
      }

      entries.push_back({{id, member.bytes}, {0, 0, {}, {}, index}});
    }

    if (stamp(path_) != archiveStamp_) {
      fail(ErrorCode::IO_ERROR, "Comic archive changed during indexing");
    }
  }

  void indexArchive(std::vector<Entry> &entries) {
    ZipReader zip(path_, archiveStamp_, limits_);

    const auto count = mz_zip_reader_get_num_files(zip.get());

    if (count > limits_.maxPages)
      fail(ErrorCode::LIMIT_EXCEEDED, "Comic archive has too many entries");

    std::size_t metadata{};
    std::set<std::string> identities;

    charge(metadata, static_cast<std::size_t>(count) * INDEX_ENTRY_CHARGE, limits_.maxIndexBytes);
    zip.checkMetadata(metadata);
    entries.reserve(count);

    for (mz_uint index = 0; index < count; ++index) {
      mz_zip_archive_file_stat stat{};

      if (!mz_zip_reader_file_stat(zip.get(), index, &stat))
        zip.error("Cannot read comic member metadata");

      const auto nameBytes = mz_zip_reader_get_filename(zip.get(), index, nullptr, 0);

      if (nameBytes == 0)
        zip.error("Comic member name is missing");

      charge(metadata, static_cast<std::size_t>(nameBytes) * 3, limits_.maxIndexBytes);
      zip.checkMetadata(metadata);

      std::string name(nameBytes, '\0');

      if (mz_zip_reader_get_filename(zip.get(), index, name.data(), nameBytes) != nameBytes)
        zip.error("Cannot read complete comic member name");

      name.pop_back();

      const auto id = memberId(std::move(name), stat.m_is_directory != 0);

      if (!identities.insert(folded(id)).second)
        fail(ErrorCode::INVALID_DOCUMENT, "Comic archive contains duplicate or case-ambiguous member names");

      if (stat.m_is_directory || !pageSuffix(id))
        continue;

      if (stat.m_is_encrypted || !stat.m_is_supported)
        fail(ErrorCode::UNSUPPORTED_FORMAT, "Comic page compression or encryption is unsupported");

      if (stat.m_uncomp_size == 0 || stat.m_uncomp_size > limits_.maxPageBytes ||
          stat.m_uncomp_size > std::numeric_limits<std::size_t>::max()) {
        fail(ErrorCode::LIMIT_EXCEEDED, "Comic page exceeds the configured encoded byte limit");
      }

      entries.push_back({{id, stat.m_uncomp_size}, {index, stat.m_crc32, {}, {}}});
    }

    if (stamp(path_) != archiveStamp_)
      fail(ErrorCode::IO_ERROR, "Comic archive changed during indexing");
  }

  void indexFolder(std::vector<Entry> &entries) {
    std::size_t count{}, metadata{};
    std::set<std::string> identities;

    if (reparse(path_))
      fail(ErrorCode::INVALID_DOCUMENT, "Comic folders may not be reparse points or symbolic links");

    for (const auto &item : fs::recursive_directory_iterator(path_)) {
      if (++count > limits_.maxPages)
        fail(ErrorCode::LIMIT_EXCEEDED, "Comic folder has too many entries");

      const auto id = memberId(utf8(item.path().lexically_relative(path_)));

      charge(metadata, INDEX_ENTRY_CHARGE, limits_.maxIndexBytes);
      charge(metadata, id.size() * 3, limits_.maxIndexBytes);

      if (reparse(item.path()))
        fail(ErrorCode::INVALID_DOCUMENT, "Comic folders may not contain reparse points or symbolic links");

      if (!identities.insert(folded(id)).second)
        fail(ErrorCode::INVALID_DOCUMENT, "Comic folder contains case-ambiguous names");

      if (!item.is_regular_file() || !pageSuffix(id))
        continue;

      const auto captured = stamp(item.path());

      if (captured.bytes == 0 || captured.bytes > limits_.maxPageBytes ||
          captured.bytes > std::numeric_limits<std::size_t>::max()) {
        fail(ErrorCode::LIMIT_EXCEEDED, "Comic page exceeds the configured encoded byte limit");
      }

      const auto &native = item.path().native();

      if (native.capacity() >= std::numeric_limits<std::size_t>::max() / sizeof(fs::path::value_type))
        fail(ErrorCode::LIMIT_EXCEEDED, "Comic page path size is not representable");

      // Each retained Location owns its full native path, including the common root.
      charge(metadata, (native.capacity() + 1) * sizeof(fs::path::value_type), limits_.maxIndexBytes);

      for ([[maybe_unused]] const auto &component : item.path())
        charge(metadata, sizeof(fs::path) + sizeof(std::string), limits_.maxIndexBytes);

      entries.push_back({{id, captured.bytes}, {0, 0, item.path(), captured}});
    }
  }

  std::vector<std::uint8_t> readFolderPage(std::size_t index, std::stop_token stop) const {
    const auto &location = locations_[index];
    auto current = path_;
    const auto relative = location.file.lexically_relative(path_);

    if (reparse(path_) || fs::canonical(path_) != path_)
      fail(ErrorCode::IO_ERROR, "Comic folder root changed since indexing");

    // Revalidate every component; a directory replaced by a junction must not redirect a read.
    for (const auto &component : relative) {
      current /= component;

      if (reparse(current))
        fail(ErrorCode::IO_ERROR, "Comic page path became a reparse point or symbolic link");
    }

    if (stamp(location.file) != location.fileStamp)
      fail(ErrorCode::IO_ERROR, "Comic page changed since indexing");

    std::ifstream input(location.file, std::ios::binary);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(pages_[index].encodedBytes));

    if (!input)
      fail(ErrorCode::IO_ERROR, "Cannot open comic page");

    for (std::size_t offset = 0; offset < bytes.size();) {
      cancelled(stop);

      const auto amount = std::min(IO_CHUNK_BYTES, bytes.size() - offset);

      if (!input.read(reinterpret_cast<char *>(bytes.data() + offset), static_cast<std::streamsize>(amount)))
        fail(ErrorCode::IO_ERROR, "Cannot read the complete comic page");

      offset += amount;
    }

    cancelled(stop);

    if (stamp(location.file) != location.fileStamp)
      fail(ErrorCode::IO_ERROR, "Comic page changed during read");

    return bytes;
  }

  fs::path path_;
  std::string title_;
  ComicKind kind_;
  ComicLimits limits_;
  Stamp archiveStamp_;
  std::vector<ComicPageInfo> pages_;
  std::vector<Location> locations_;
  std::uint64_t fingerprint_{FNV_OFFSET};
};
} // namespace

bool isComicPath(const fs::path &path) {
  try {
    if (fs::is_directory(path)) {
      return true;
    }

    const auto extension = folded(utf8(path.extension()));
    const bool comicExtension =
      extension == ".cbz" || extension == ".cbr" || extension == ".rar" || extension == ".cb7" || extension == ".7z";

    if (!fs::exists(path)) {
      return comicExtension;
    }

    const auto format = formats::detectSource(path);

    return format == formats::SourceFormat::ZIP_COMIC || format == formats::SourceFormat::RAR_COMIC ||
           format == formats::SourceFormat::SEVEN_ZIP_COMIC ||
           (format == formats::SourceFormat::UNKNOWN && comicExtension);
  } catch (const fs::filesystem_error &) {
    fail(ErrorCode::IO_ERROR, "Cannot inspect comic source path");
  }
}

std::shared_ptr<const ComicSource> openComic(const fs::path &path, ComicLimits limits) {
  if (limits.maxPages == 0 || limits.maxPageBytes == 0 || limits.maxIndexBytes == 0 || limits.maxArchiveBytes == 0 ||
      limits.maxRarDictionaryBytes == 0 || limits.maxRarWorkBytes == 0 || limits.maxRarHeaderBytes == 0 ||
      limits.maxSevenZipMemoryBytes == 0 || limits.maxSevenZipWorkBytes == 0 ||
      limits.maxPages > std::numeric_limits<std::size_t>::max() / INDEX_ENTRY_CHARGE) {
    fail(ErrorCode::LIMIT_EXCEEDED, "Comic source limits must be positive and representable");
  }

  try {
    if (reparse(path)) {
      fail(ErrorCode::INVALID_DOCUMENT, "Comic source may not be a reparse point or symbolic link");
    }

    const auto canonical = fs::canonical(path);
    auto kind = ComicKind::DIRECTORY;

    if (!fs::is_directory(canonical)) {
      if (stamp(canonical).bytes > limits.maxArchiveBytes) {
        fail(ErrorCode::LIMIT_EXCEEDED, "Comic archive exceeds the configured file limit");
      }

      const auto format = formats::detectSource(canonical, limits.maxPages, limits.maxIndexBytes);
      const auto extension = folded(utf8(path.extension()));

      if (format == formats::SourceFormat::RAR_COMIC ||
          (format == formats::SourceFormat::UNKNOWN && (extension == ".rar" || extension == ".cbr"))) {
        kind = ComicKind::CBR;
      } else if (format == formats::SourceFormat::SEVEN_ZIP_COMIC ||
                 (format == formats::SourceFormat::UNKNOWN && (extension == ".cb7" || extension == ".7z"))) {
        kind = ComicKind::CB7;
      } else if (format == formats::SourceFormat::ZIP_COMIC ||
                 (format == formats::SourceFormat::UNKNOWN && extension == ".cbz")) {
        kind = ComicKind::CBZ;
      } else {
        fail(ErrorCode::UNSUPPORTED_FORMAT, "Expected a ZIP/RAR/7z comic archive or image folder");
      }
    }

    return std::make_shared<IndexedComic>(canonical, kind, limits);
  } catch (const fs::filesystem_error &) {
    fail(ErrorCode::IO_ERROR, "Cannot open comic source filesystem path");
  }
}
} // namespace reader
