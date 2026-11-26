// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif

#include "seven_zip_archive.hpp"
#include "seven_zip_budget.h"

#include <algorithm>
#include <archive.h>
#include <archive_entry.h>
#include <array>
#include <cerrno>
#include <cstring>
#include <exception>
#include <fstream>
#include <limits>
#include <memory>

#ifndef _WIN32
#  include <locale.h>
#endif

namespace reader::formats {
namespace {
constexpr std::size_t IO_BYTES = 64 * 1024;
constexpr std::size_t MEMBER_CHARGE = 2 * sizeof(SevenZipMember) + 8 * sizeof(void *);

[[noreturn]] void invalid(std::string_view message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string(message));
}

[[noreturn]] void unsupported(std::string_view message) {
  throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, std::string(message));
}

void checkWork(std::uint64_t bytes) {
  if (!readerSevenZipUseWork(bytes)) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "7z comic work exceeds the configured limit");
  }
}

void charge(std::size_t &used, std::size_t bytes, std::size_t limit) {
  if (bytes > limit - std::min(used, limit)) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "7z comic index exceeds the configured metadata limit");
  }

  used += bytes;
}

struct ArchiveIo {
  std::ifstream stream;
  std::array<char, IO_BYTES> buffer{};
  std::uint64_t bytes{}, position{};
  std::exception_ptr failure;

  static la_ssize_t read(struct archive *, void *opaque, const void **output) noexcept {
    auto &io = *static_cast<ArchiveIo *>(opaque);

    try {
      const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(io.bytes - io.position, IO_BYTES));

      checkWork(amount + 1);

      if (!io.stream.read(io.buffer.data(), static_cast<std::streamsize>(amount))) {
        throw ReaderError(ErrorCode::IO_ERROR, "Cannot read complete 7z comic input");
      }

      io.position += amount;
      *output = io.buffer.data();

      return static_cast<la_ssize_t>(amount);
    } catch (...) {
      io.failure = std::current_exception();
      *output = nullptr;

      return -1;
    }
  }

  static la_int64_t seek(struct archive *, void *opaque, la_int64_t offset, int origin) noexcept {
    auto &io = *static_cast<ArchiveIo *>(opaque);

    try {
      checkWork(1);

      const auto base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? io.position : io.bytes;
      const auto distance =
        offset < 0 ? static_cast<std::uint64_t>(-(offset + 1)) + 1 : static_cast<std::uint64_t>(offset);

      if ((origin != SEEK_SET && origin != SEEK_CUR && origin != SEEK_END) ||
          (offset < 0 ? distance > base : distance > io.bytes - base)) {
        invalid("7z input seek extends outside its source");
      }

      const auto next = offset < 0 ? base - distance : base + distance;

      io.stream.clear();
      io.stream.seekg(static_cast<std::streamoff>(next));

      if (!io.stream) {
        throw ReaderError(ErrorCode::IO_ERROR, "Cannot seek 7z comic input");
      }

      io.position = next;

      return static_cast<la_int64_t>(next);
    } catch (...) {
      io.failure = std::current_exception();

      return ARCHIVE_FATAL;
    }
  }

  static la_int64_t skip(struct archive *archive, void *opaque, la_int64_t amount) noexcept {
    if (amount < 0) {
      return 0;
    }

    auto &io = *static_cast<ArchiveIo *>(opaque);
    const auto before = io.position;
    const auto after = seek(archive, opaque, amount, SEEK_CUR);

    return after < 0 ? -1 : static_cast<la_int64_t>(io.position - before);
  }
};

class ArchiveLocale {
public:
#ifndef _WIN32
  ArchiveLocale() {
    // libarchive converts UTF-16 entry names through the calling thread's locale.
    // Keep this operation UTF-8 without changing the application's global locale.
    locale_ = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);

    if (!locale_) {
      locale_ = newlocale(LC_CTYPE_MASK, "C.utf8", nullptr);
    }

    if (!locale_) {
      throw ReaderError(ErrorCode::IO_ERROR, "A UTF-8 thread locale is required for7z member names");
    }

    previous_ = uselocale(locale_);

    if (!previous_) {
      freelocale(locale_);
      locale_ = nullptr;

      throw ReaderError(ErrorCode::IO_ERROR, "Cannot select the7z UTF-8 thread locale");
    }
  }

  ~ArchiveLocale() {
    uselocale(previous_);
    freelocale(locale_);
  }

  ArchiveLocale(const ArchiveLocale &) = delete;
  ArchiveLocale &operator=(const ArchiveLocale &) = delete;

private:
  locale_t locale_{};
  locale_t previous_{};
#endif
};

struct ArchiveDelete {
  void operator()(struct archive *value) const noexcept {
    archive_read_free(value);
  }
};

class ArchiveReader {
public:
  ArchiveReader(const std::filesystem::path &path, const ComicLimits &limits, std::stop_token stop)
      : budget_(limits.maxSevenZipMemoryBytes, limits.maxSevenZipWorkBytes, stop) {
    budget_.check();
    io_.stream.open(path, std::ios::binary);

    if (!io_.stream) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot open 7z comic archive");
    }

    io_.bytes = std::filesystem::file_size(path);

    if (io_.bytes > limits.maxArchiveBytes ||
        io_.bytes > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "7z archive exceeds the configured file limit");
    }

    std::array<unsigned char, 6> signature{};
    constexpr std::array<unsigned char, 6> SIGNATURE{'7', 'z', 0xbc, 0xaf, 0x27, 0x1c};

    if (!io_.stream.read(reinterpret_cast<char *>(signature.data()), signature.size()) || signature != SIGNATURE) {
      invalid("Expected a complete 7z comic signature");
    }

    io_.stream.seekg(0);
    archive_.reset(archive_read_new());

    if (!archive_) {
      throw std::bad_alloc{};
    }

    check(archive_read_support_filter_none(archive_.get()));
    check(archive_read_support_format_7zip(archive_.get()));
    check(archive_read_set_seek_callback(archive_.get(), ArchiveIo::seek));
    check(archive_read_open2(archive_.get(), &io_, nullptr, ArchiveIo::read, ArchiveIo::skip, nullptr));
  }

  void check(int result) {
    budget_.check();

    if (io_.failure) {
      std::rethrow_exception(io_.failure);
    }

    if (result == ARCHIVE_OK || result == ARCHIVE_EOF) {
      return;
    }

    if (archive_errno(archive_.get()) == ENOMEM) {
      throw std::bad_alloc{};
    }

    const auto *message = archive_error_string(archive_.get());
    const std::string_view text = message ? message : "Cannot decode 7z comic archive";

    if (text.find("Unsupported 7z comic codec") != std::string_view::npos ||
        text.find("encrypted") != std::string_view::npos || text.find("not supported") != std::string_view::npos) {
      unsupported(text);
    }

    invalid(text);
  }

  archive_entry *next() {
    budget_.check();
    checkWork(1);

    archive_entry *entry{};
    const auto result = archive_read_next_header(archive_.get(), &entry);

    check(result);

    return result == ARCHIVE_EOF ? nullptr : entry;
  }

  void skip() {
    budget_.check();
    checkWork(1);
    check(archive_read_data_skip(archive_.get()));
  }

  std::vector<std::uint8_t> data(std::uint64_t expected) {
    std::vector<std::uint8_t> output(static_cast<std::size_t>(expected));
    std::uint64_t produced{};

    for (;;) {
      budget_.check();
      checkWork(1);

      const void *bytes{};
      std::size_t size{};
      la_int64_t offset{};
      const auto result = archive_read_data_block(archive_.get(), &bytes, &size, &offset);

      check(result);

      if (result == ARCHIVE_EOF) {
        break;
      }

      if (offset < 0 || static_cast<std::uint64_t>(offset) != produced || size > expected - produced) {
        invalid("7z member produced an invalid size or sparse range");
      }

      if (size != 0) {
        std::memcpy(output.data() + static_cast<std::size_t>(produced), bytes, size);
      }

      produced += size;
    }

    if (produced != expected) {
      invalid("7z member did not produce its complete declared size");
    }

    return output;
  }

private:
  // Locale, budget and callback owner outlive archive_read_free, including failed construction.
  ArchiveLocale locale_;
  SevenZipBudget budget_;
  ArchiveIo io_;
  std::unique_ptr<struct archive, ArchiveDelete> archive_;
};

SevenZipMember memberInfo(archive_entry *entry, std::size_t maxNameBytes) {
  if (archive_entry_is_encrypted(entry) > 0 || archive_entry_symlink(entry) || archive_entry_hardlink(entry)) {
    unsupported("Encrypted and linked 7z members are unsupported");
  }

  const auto type = archive_entry_filetype(entry);

  if (type != AE_IFREG && type != AE_IFDIR) {
    unsupported("7z special file entry is unsupported");
  }

  const auto *name = archive_entry_pathname_utf8(entry);

  if (!name || !archive_entry_size_is_set(entry) || archive_entry_size(entry) < 0) {
    invalid("7z member has an invalid UTF-8 name or declared size");
  }

  if (std::string_view(name).size() > maxNameBytes) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "7z member name exceeds the configured metadata limit");
  }

  return {name, static_cast<std::uint64_t>(archive_entry_size(entry)), type == AE_IFDIR};
}
} // namespace

SevenZipIndex inspectSevenZip(const std::filesystem::path &path, const ComicLimits &limits, std::stop_token stop) {
  ArchiveReader reader(path, limits, stop);
  SevenZipIndex index;

  while (auto *entry = reader.next()) {
    if (index.members.size() >= limits.maxPages) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "7z archive exceeds the configured entry limit");
    }

    charge(index.metadataBytes, MEMBER_CHARGE, limits.maxIndexBytes);

    auto member = memberInfo(entry, limits.maxIndexBytes - index.metadataBytes);

    charge(index.metadataBytes, member.name.size(), limits.maxIndexBytes);
    index.members.push_back(std::move(member));
    reader.skip();
  }

  return index;
}

std::vector<std::uint8_t> readSevenZipPage(const std::filesystem::path &path, std::size_t memberIndex,
                                           std::string_view name, std::uint64_t bytes, const ComicLimits &limits,
                                           std::stop_token stop) {
  if (bytes > limits.maxPageBytes || bytes > std::numeric_limits<std::size_t>::max() ||
      memberIndex >= limits.maxPages) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "7z indexed page exceeds the configured limit");
  }

  ArchiveReader reader(path, limits, stop);

  for (std::size_t index = 0; index <= memberIndex; ++index) {
    auto *entry = reader.next();

    if (!entry) {
      invalid("7z indexed page no longer exists");
    }

    auto member = memberInfo(entry, limits.maxIndexBytes);

    if (index == memberIndex) {
      std::ranges::replace(member.name, '\\', '/');

      if (member.directory || member.name != name || member.bytes != bytes) {
        invalid("7z indexed page identity or size changed");
      }

      return reader.data(bytes);
    }

    reader.skip();
  }

  invalid("7z indexed page no longer exists");
}
} // namespace reader::formats
