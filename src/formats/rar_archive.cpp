// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif

#include "rar_archive.hpp"

#include <algorithm>
#include <archive.h>
#include <archive_entry.h>
#include <array>
#include <cerrno>
#include <cstring>
#include <exception>
#include <fstream>
#include <limits>
#include <miniz.h>
#include <optional>

namespace reader::formats {
namespace {
constexpr std::size_t IO_BYTES = 64 * 1024;
constexpr std::uint64_t RAR4_COMPRESSED_DICTIONARY = 256ULL * 1024 * 1024;
constexpr std::uint64_t RAR5_BASE_DICTIONARY = 128ULL * 1024;
constexpr std::uint64_t RAR5_MAX_DICTIONARY = 64ULL * 1024 * 1024;
constexpr std::size_t LIBRARY_HEADER_LIMIT = 2 * 1024 * 1024;
constexpr std::size_t HEADER_RECORD_CHARGE = sizeof(RarMember) + 8 * sizeof(void *);

[[noreturn]] void invalid(std::string_view message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string(message));
}

[[noreturn]] void unsupported(std::string_view message) {
  throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, std::string(message));
}

void checkStop(std::stop_token stop) {
  if (stop.stop_requested()) {
    throw ReaderError(ErrorCode::IO_ERROR, "Comic page read cancelled");
  }
}

void admit(std::uintmax_t &used, std::uintmax_t bytes, std::uintmax_t limit, std::string_view what) {
  if (bytes > limit - std::min(used, limit)) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::string(what));
  }

  used += bytes;
}

std::uint64_t little(std::span<const std::uint8_t> bytes, std::size_t position, std::size_t count) {
  if (position > bytes.size() || count > bytes.size() - position) {
    invalid("Truncated RAR header field");
  }

  std::uint64_t value{};

  for (std::size_t part = 0; part < count; ++part) {
    value |= static_cast<std::uint64_t>(bytes[position + part]) << (part * 8);
  }

  return value;
}

class Fields {
public:
  explicit Fields(std::span<const std::uint8_t> bytes) : bytes_(bytes) {
  }

  std::uint64_t integer() {
    std::uint64_t value{};

    for (unsigned part = 0; part < 10; ++part) {
      if (position_ == bytes_.size()) {
        invalid("Truncated RAR variable integer");
      }

      const auto byte = bytes_[position_++];

      if (part == 9 && byte > 1) {
        invalid("RAR variable integer overflows");
      }

      value |= static_cast<std::uint64_t>(byte & 0x7f) << (part * 7);

      if ((byte & 0x80) == 0) {
        return value;
      }
    }

    invalid("RAR variable integer is too long");
  }

  std::span<const std::uint8_t> take(std::uint64_t count) {
    if (count > bytes_.size() - position_) {
      invalid("RAR header field extends outside its owner");
    }

    const auto result = bytes_.subspan(position_, static_cast<std::size_t>(count));

    position_ += static_cast<std::size_t>(count);

    return result;
  }

  std::size_t remaining() const {
    return bytes_.size() - position_;
  }

private:
  std::span<const std::uint8_t> bytes_;
  std::size_t position_{};
};

class RawReader {
public:
  RawReader(const std::filesystem::path &path, const ComicLimits &limits, std::stop_token stop)
      : limits_(limits), stop_(stop), stream_(path, std::ios::binary), bytes_(std::filesystem::file_size(path)) {
    if (!stream_) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot open RAR comic archive");
    }

    if (bytes_ > limits.maxArchiveBytes ||
        bytes_ > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max())) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RAR archive exceeds the configured file limit");
    }
  }

  void read(std::uint64_t position, std::span<std::uint8_t> destination) {
    checkStop(stop_);

    if (position > bytes_ || destination.size() > bytes_ - position) {
      invalid("RAR block extends outside the archive");
    }

    admit(work_, destination.size(), limits_.maxRarWorkBytes, "RAR header work exceeds the configured limit");
    stream_.seekg(static_cast<std::streamoff>(position));

    if (!stream_.read(reinterpret_cast<char *>(destination.data()), static_cast<std::streamsize>(destination.size()))) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot read complete RAR header");
    }
  }

  std::uint64_t bytes() const {
    return bytes_;
  }

  std::uintmax_t work() const {
    return work_;
  }

private:
  const ComicLimits &limits_;
  std::stop_token stop_;
  std::ifstream stream_;
  std::uint64_t bytes_{};
  std::uintmax_t work_{};
};

void metadata(RarIndex &index, std::uintmax_t bytes, const ComicLimits &limits) {
  auto used = static_cast<std::uintmax_t>(index.metadataBytes);

  admit(used, bytes, limits.maxIndexBytes, "RAR metadata exceeds the configured index limit");
  index.metadataBytes = static_cast<std::size_t>(used);
}

void member(RarIndex &index, RarMember value, const ComicLimits &limits) {
  if (index.members.size() >= limits.maxPages) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RAR archive has too many entries");
  }

  metadata(index, sizeof(RarMember), limits);
  index.members.push_back(std::move(value));
}

std::vector<std::uint8_t> header(RawReader &input, std::uint64_t offset, std::uint64_t size, RarIndex &index,
                                 const ComicLimits &limits) {
  if (size > std::min(limits.maxRarHeaderBytes, LIBRARY_HEADER_LIMIT)) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RAR header exceeds the configured header limit");
  }

  metadata(index, size + HEADER_RECORD_CHARGE, limits);

  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));

  input.read(offset, bytes);

  return bytes;
}

void attributes(std::uint64_t host, std::uint64_t value, bool directory, bool rar5) {
  const bool unixHost = host == (rar5 ? 1U : 3U);
  const auto type = value & 0170000;

  if ((unixHost && type != 0 && type != (directory ? 0040000U : 0100000U)) || (!unixHost && (value & 0x400) != 0)) {
    unsupported("RAR links, redirections and special files are unsupported");
  }
}

void scanRar4(RawReader &input, RarIndex &index, const ComicLimits &limits) {
  std::uint64_t position = 7;
  bool main{};
  bool ended{};

  while (position < input.bytes()) {
    std::array<std::uint8_t, 7> prefix{};

    input.read(position, prefix);

    const auto type = prefix[2];
    const auto flags = little(prefix, 3, 2);
    const auto size = little(prefix, 5, 2);

    if (size < prefix.size()) {
      invalid("Invalid RAR4 header size");
    }

    const auto bytes = header(input, position, size, index, limits);

    if ((mz_crc32(0, bytes.data() + 2, bytes.size() - 2) & 0xffff) != little(bytes, 0, 2)) {
      invalid("RAR4 header checksum mismatch");
    }

    std::uint64_t packed = flags & 0x8000 ? little(bytes, 7, 4) : 0;

    if (type == 0x73) {
      if (main || position != 7) {
        invalid("Duplicate or misplaced RAR4 main header");
      }

      main = true;

      if ((flags & (0x1 | 0x80)) != 0) {
        unsupported("Encrypted and split RAR archives are unsupported");
      }

      if ((flags & 0x8) != 0) {
        unsupported("Solid RAR4 archives are unsupported");
      }
    } else if (type == 0x74 || type == 0x7a) {
      if (!main || bytes.size() < 32) {
        invalid("Invalid RAR4 file header");
      }

      if ((flags & (0x1 | 0x2 | 0x4 | 0x400)) != 0) {
        unsupported("Encrypted and split RAR members are unsupported");
      }

      if ((flags & 0x10) != 0) {
        unsupported("Solid RAR4 members are unsupported");
      }

      packed = little(bytes, 7, 4);

      auto unpacked = little(bytes, 11, 4);
      const auto nameBytes = little(bytes, 26, 2);
      const auto highBytes = (flags & 0x100) != 0 ? 8U : 0U;

      if (highBytes) {
        packed |= little(bytes, 32, 4) << 32;
        unpacked |= little(bytes, 36, 4) << 32;
      }

      if (nameBytes > bytes.size() - std::min<std::size_t>(bytes.size(), 32 + highBytes)) {
        invalid("RAR4 name extends outside its header");
      }

      if ((flags & 0x200) == 0 &&
          std::ranges::find(std::span(bytes).subspan(32 + highBytes, static_cast<std::size_t>(nameBytes)), 0) !=
            std::span(bytes).subspan(32 + highBytes, static_cast<std::size_t>(nameBytes)).end()) {
        invalid("RAR4 member name contains NUL");
      }

      const bool directory = (flags & 0xe0) == 0xe0;
      const auto method = bytes[25];

      attributes(bytes[15], little(bytes, 28, 4), directory, false);

      if (!directory && method != 0x30 && (method < 0x31 || method > 0x35 || bytes[24] != 29)) {
        unsupported("RAR4 compression variant is unsupported");
      }

      if (!directory && method != 0x30 && limits.maxRarDictionaryBytes < RAR4_COMPRESSED_DICTIONARY) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED,
                          "Compressed RAR4 requires conservative 256 MiB dictionary admission");
      }

      if (type == 0x74) {
        member(index, {{}, unpacked, static_cast<std::uint32_t>(little(bytes, 16, 4)), directory, true}, limits);
      } else {
        admit(index.serviceWorkBytes, unpacked, limits.maxRarWorkBytes,
              "RAR service work exceeds the configured limit");
      }
    } else if (type == 0x7b) {
      if ((flags & 1) != 0) {
        unsupported("Split RAR archives are unsupported");
      }

      ended = true;
    } else if (type < 0x75 || type > 0x79) {
      unsupported("RAR4 header variant is unsupported");
    }

    if (size > input.bytes() - position || packed > input.bytes() - position - size) {
      invalid("RAR4 data range extends outside the archive");
    }

    position += size + packed;

    if (ended) {
      if (position != input.bytes()) {
        invalid("Unexpected trailing data after RAR4 end header");
      }

      break;
    }
  }

  if (!main || index.members.empty()) {
    invalid("RAR archive has no file headers");
  }
}

void extras(std::span<const std::uint8_t> bytes) {
  Fields records(bytes);

  while (records.remaining()) {
    const auto size = records.integer();
    Fields record(records.take(size));
    const auto type = record.integer();

    if (type == 1) {
      unsupported("Encrypted RAR members are unsupported");
    }

    if (type == 5) {
      unsupported("RAR links and file redirections are unsupported");
    }
  }
}

void scanRar5(RawReader &input, RarIndex &index, const ComicLimits &limits) {
  std::uint64_t position = 8;
  bool main{};
  bool ended{};

  while (position < input.bytes()) {
    std::array<std::uint8_t, 14> prefix{};
    const auto prefixSize = static_cast<std::size_t>(std::min<std::uint64_t>(prefix.size(), input.bytes() - position));

    input.read(position, std::span(prefix).first(prefixSize));

    if (prefixSize < 5) {
      invalid("Truncated RAR5 block header");
    }

    Fields sizeField{std::span(prefix).subspan(4, prefixSize - 4)};
    const auto bodySize = sizeField.integer();
    const auto sizeBytes = prefixSize - 4 - sizeField.remaining();

    if (bodySize > LIBRARY_HEADER_LIMIT - sizeBytes) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RAR5 header exceeds library header admission");
    }

    const auto bytes = header(input, position, 4 + sizeBytes + bodySize, index, limits);

    if (mz_crc32(0, bytes.data() + 4, bytes.size() - 4) != little(bytes, 0, 4)) {
      invalid("RAR5 header checksum mismatch");
    }

    Fields fields{std::span(bytes).subspan(4 + sizeBytes)};
    const auto type = fields.integer();
    const auto flags = fields.integer();
    const auto extraSize = flags & 1 ? fields.integer() : 0;
    const auto packed = flags & 2 ? fields.integer() : 0;

    if ((flags & (0x8 | 0x10)) != 0) {
      unsupported("Split RAR members are unsupported");
    }

    if (extraSize > fields.remaining()) {
      invalid("RAR5 extra area extends outside its header");
    }

    if (type == 1) {
      if (main || position != 8) {
        invalid("Duplicate or misplaced RAR5 main header");
      }

      const auto archiveFlags = fields.integer();

      if ((archiveFlags & 3) != 0) {
        unsupported("Split RAR archives are unsupported");
      }

      main = true;
      index.solid = (archiveFlags & 4) != 0;
    } else if (type == 2 || type == 3) {
      if (!main) {
        invalid("RAR5 file precedes the main header");
      }

      const auto fileFlags = fields.integer();
      const auto unpacked = fields.integer();
      const auto fileAttributes = fields.integer();
      const bool directory = (fileFlags & 1) != 0;

      if ((fileFlags & 8) != 0) {
        unsupported("RAR members with unknown decoded size are unsupported");
      }

      if ((fileFlags & 2) != 0) {
        fields.take(4);
      }

      const auto crc = fileFlags & 4 ? little(fields.take(4), 0, 4) : 0;
      const auto compression = fields.integer();
      const auto host = fields.integer();
      const auto nameSize = fields.integer();
      const auto dictionary = directory ? 0 : RAR5_BASE_DICTIONARY << ((compression >> 10) & 15);
      const auto method = (compression >> 7) & 7;

      attributes(host, fileAttributes, directory, true);

      if ((compression & 0x3f) != 0 || method > 5) {
        unsupported("RAR5 compression variant is unsupported");
      }

      if (dictionary > RAR5_MAX_DICTIONARY) {
        unsupported("RAR5 dictionary exceeds the supported 64 MiB window");
      }

      if (method != 0 && dictionary > limits.maxRarDictionaryBytes) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RAR5 dictionary exceeds the configured admission limit");
      }

      if ((compression & 0x40) != 0 && !index.solid) {
        invalid("RAR5 solid member lacks a solid archive declaration");
      }

      if (nameSize == 0 || nameSize >= 2048 ||
          nameSize > fields.remaining() - std::min<std::uint64_t>(extraSize, fields.remaining())) {
        invalid("Invalid or unsupported RAR5 name length");
      }

      const auto name = fields.take(nameSize);

      if (std::ranges::find(name, 0) != name.end()) {
        invalid("RAR5 member name contains NUL");
      }

      if (extraSize > fields.remaining()) {
        invalid("RAR5 extra area overlaps its file fields");
      }

      extras(std::span(bytes).last(static_cast<std::size_t>(extraSize)));

      if (type == 2) {
        if (index.members.size() >= limits.maxPages) {
          throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RAR archive has too many entries");
        }

        metadata(index, name.size(), limits);
        member(index,
               {std::string(reinterpret_cast<const char *>(name.data()), name.size()), unpacked,
                static_cast<std::uint32_t>(crc), directory, (fileFlags & 4) != 0},
               limits);
      } else {
        admit(index.serviceWorkBytes, unpacked, limits.maxRarWorkBytes,
              "RAR service work exceeds the configured limit");
      }
    } else if (type == 4) {
      unsupported("Encrypted RAR headers are unsupported");
    } else if (type == 5) {
      if ((fields.integer() & 1) != 0) {
        unsupported("Split RAR archives are unsupported");
      }

      ended = true;
    } else if ((flags & 4) == 0) {
      unsupported("RAR5 critical header variant is unsupported");
    }

    if (bytes.size() > input.bytes() - position || packed > input.bytes() - position - bytes.size()) {
      invalid("RAR5 data range extends outside the archive");
    }

    position += bytes.size() + packed;

    if (ended) {
      if (position != input.bytes()) {
        invalid("Unexpected trailing data after RAR5 end header");
      }

      break;
    }
  }

  if (!main || !ended || index.members.empty()) {
    invalid("Incomplete RAR5 archive");
  }
}

RarIndex inspectHeaders(const std::filesystem::path &path, const ComicLimits &limits, std::stop_token stop) {
  RawReader input(path, limits, stop);
  std::array<std::uint8_t, 8> signature{};

  if (input.bytes() < 8) {
    invalid("Truncated RAR signature");
  }

  input.read(0, signature);

  constexpr std::array<std::uint8_t, 7> RAR4_SIGNATURE{'R', 'a', 'r', '!', 0x1a, 7, 0};
  constexpr std::array<std::uint8_t, 8> RAR5_SIGNATURE{'R', 'a', 'r', '!', 0x1a, 7, 1, 0};
  RarIndex index;

  if (std::equal(RAR4_SIGNATURE.begin(), RAR4_SIGNATURE.end(), signature.begin())) {
    scanRar4(input, index, limits);
  } else if (signature == RAR5_SIGNATURE) {
    index.rar5 = true;
    scanRar5(input, index, limits);
  } else {
    invalid("Expected a RAR4 or RAR5 comic signature");
  }

  index.workBytes = input.work();
  admit(index.workBytes, index.serviceWorkBytes, limits.maxRarWorkBytes,
        "RAR service work exceeds the configured limit");

  return index;
}

struct ArchiveIo {
  std::ifstream stream;
  std::array<char, IO_BYTES> buffer{};
  std::uint64_t bytes{}, position{};
  std::uintmax_t work{}, limit{};
  std::stop_token stop;
  std::exception_ptr failure;

  static la_ssize_t read(struct archive *, void *opaque, const void **output) noexcept {
    auto &io = *static_cast<ArchiveIo *>(opaque);

    try {
      checkStop(io.stop);

      const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(io.buffer.size(), io.bytes - io.position));

      admit(io.work, count, io.limit, "RAR input/decoded work exceeds the configured limit");

      if (!io.stream.read(io.buffer.data(), static_cast<std::streamsize>(count))) {
        throw ReaderError(ErrorCode::IO_ERROR, "Cannot read complete RAR input block");
      }

      io.position += count;
      *output = io.buffer.data();

      return static_cast<la_ssize_t>(count);
    } catch (...) {
      io.failure = std::current_exception();
      *output = nullptr;

      return -1;
    }
  }

  static la_int64_t seek(struct archive *, void *opaque, la_int64_t offset, int origin) noexcept {
    auto &io = *static_cast<ArchiveIo *>(opaque);

    try {
      checkStop(io.stop);

      const auto base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? io.position : io.bytes;
      const auto distance =
        offset < 0 ? static_cast<std::uint64_t>(-(offset + 1)) + 1 : static_cast<std::uint64_t>(offset);

      if ((origin != SEEK_SET && origin != SEEK_CUR && origin != SEEK_END) ||
          (offset < 0 ? distance > base : distance > io.bytes - base)) {
        invalid("RAR input seek extends outside its source");
      }

      const auto next = offset < 0 ? base - distance : base + distance;

      io.stream.clear();
      io.stream.seekg(static_cast<std::streamoff>(next));

      if (!io.stream) {
        throw ReaderError(ErrorCode::IO_ERROR, "Cannot seek RAR input");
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

struct ArchiveDelete {
  void operator()(struct archive *value) const noexcept {
    archive_read_free(value);
  }
};

class ArchiveReader {
public:
  ArchiveReader(const std::filesystem::path &path, const ComicLimits &limits, std::stop_token stop,
                std::uintmax_t admittedWork) {
    checkStop(stop);
    io_.stream.open(path, std::ios::binary);
    io_.bytes = std::filesystem::file_size(path);

    if (io_.bytes > limits.maxArchiveBytes ||
        io_.bytes > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max())) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RAR archive exceeds the configured file limit");
    }

    io_.limit = limits.maxRarWorkBytes;
    io_.stop = stop;
    admit(io_.work, admittedWork, io_.limit, "RAR service work exceeds the configured limit");

    if (!io_.stream) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot open RAR comic input");
    }

    archive_.reset(archive_read_new());

    if (!archive_) {
      throw std::bad_alloc{};
    }

    check(archive_read_support_filter_none(archive_.get()));
    check(archive_read_support_format_rar(archive_.get()));
    check(archive_read_support_format_rar5(archive_.get()));
    check(archive_read_set_seek_callback(archive_.get(), ArchiveIo::seek));
    check(archive_read_open2(archive_.get(), &io_, nullptr, ArchiveIo::read, ArchiveIo::skip, nullptr));
  }

  void check(int result) {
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

    invalid(message ? message : "Cannot decode RAR comic archive");
  }

  archive_entry *next() {
    checkStop(io_.stop);

    admit(io_.work, 1, io_.limit, "RAR cursor work exceeds the configured limit");

    archive_entry *entry{};
    const auto result = archive_read_next_header(archive_.get(), &entry);

    check(result);

    return result == ARCHIVE_EOF ? nullptr : entry;
  }

  void skip() {
    checkStop(io_.stop);
    admit(io_.work, 1, io_.limit, "RAR cursor work exceeds the configured limit");
    check(archive_read_data_skip(archive_.get()));
  }

  void checkOutput(std::uint64_t expected) const {
    if (expected > io_.limit - std::min(io_.work, io_.limit)) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RAR decoded work exceeds the configured limit");
    }
  }

  void data(std::uint64_t expected, std::vector<std::uint8_t> *output = nullptr,
            std::optional<std::uint32_t> expectedCrc = {}) {
    // Admit declared decoded work before entering the codec, including discarded
    // solid predecessors. The complete-size check below validates that promise.
    admit(io_.work, expected, io_.limit, "RAR decoded work exceeds the configured limit");

    std::uint64_t produced{};
    std::uint32_t crc{};

    for (;;) {
      checkStop(io_.stop);
      admit(io_.work, 1, io_.limit, "RAR cursor work exceeds the configured limit");

      const void *bytes{};
      std::size_t size{};
      la_int64_t offset{};
      const auto result = archive_read_data_block(archive_.get(), &bytes, &size, &offset);

      check(result);

      if (result == ARCHIVE_EOF) {
        break;
      }

      if (offset < 0 || static_cast<std::uint64_t>(offset) != produced || size > expected - produced) {
        invalid("RAR member produced an invalid size or sparse range");
      }

      if (expectedCrc && size != 0) {
        crc = static_cast<std::uint32_t>(mz_crc32(crc, static_cast<const unsigned char *>(bytes), size));
      }

      if (output && size != 0) {
        std::memcpy(output->data() + static_cast<std::size_t>(produced), bytes, size);
      }

      produced += size;
    }

    if (produced != expected) {
      invalid("RAR member did not produce its complete declared size");
    }

    // RAR4's EOF fast path can bypass its terminal CRC check; RAR5 treats a
    // zero-valued CRC as absent. Verify every explicitly present admitted CRC.
    if (expectedCrc && crc != *expectedCrc) {
      invalid("RAR member checksum mismatch");
    }

    checkStop(io_.stop);
  }

private:
  // The callback owner outlives archive_read_free, including constructor failures.
  ArchiveIo io_;
  std::unique_ptr<struct archive, ArchiveDelete> archive_;
};

std::string_view entryName(archive_entry *entry) {
  if (archive_entry_is_encrypted(entry) > 0 || archive_entry_symlink(entry) || archive_entry_hardlink(entry)) {
    unsupported("Encrypted and linked RAR members are unsupported");
  }

  const auto type = archive_entry_filetype(entry);

  if (type != AE_IFREG && type != AE_IFDIR) {
    unsupported("RAR special file entry is unsupported");
  }

  const auto *name = archive_entry_pathname_utf8(entry);

  if (!name) {
    unsupported("RAR member name cannot be represented as UTF-8");
  }

  return name;
}
} // namespace

RarIndex inspectRar(const std::filesystem::path &path, const ComicLimits &limits, std::stop_token stop) {
  auto index = inspectHeaders(path, limits, stop);

  if (!index.rar5) {
    ArchiveReader reader(path, limits, stop, index.workBytes);

    for (auto &member : index.members) {
      auto *entry = reader.next();

      if (!entry || archive_entry_size(entry) < 0 ||
          static_cast<std::uint64_t>(archive_entry_size(entry)) != member.bytes) {
        invalid("RAR header index disagrees with the decoder");
      }

      const auto name = entryName(entry);

      if ((archive_entry_filetype(entry) == AE_IFDIR) != member.directory) {
        invalid("RAR entry type disagrees with the admitted header");
      }

      metadata(index, name.size(), limits);
      member.name = name;
      reader.skip();
    }

    if (reader.next()) {
      invalid("RAR decoder exposes unexpected file headers");
    }
  }

  return index;
}

std::vector<std::uint8_t> readRarPage(const std::filesystem::path &path, std::size_t memberIndex, std::string_view name,
                                      std::uint64_t bytes, const ComicLimits &limits, std::stop_token stop) {
  const auto index = inspectHeaders(path, limits, stop);

  if (memberIndex >= index.members.size() || index.members[memberIndex].bytes != bytes || bytes > limits.maxPageBytes ||
      bytes > std::numeric_limits<std::size_t>::max()) {
    invalid("RAR indexed page size or identity changed");
  }

  ArchiveReader reader(path, limits, stop, index.workBytes);

  for (std::size_t current = 0; current <= memberIndex; ++current) {
    auto *entry = reader.next();

    if (!entry || archive_entry_size(entry) < 0 ||
        static_cast<std::uint64_t>(archive_entry_size(entry)) != index.members[current].bytes) {
      invalid("RAR decoder entry disagrees with the admitted header");
    }

    const auto actualName = entryName(entry);

    if (current != memberIndex) {
      if (index.solid) {
        const auto &member = index.members[current];

        reader.data(member.bytes, nullptr, member.hasCrc ? std::optional(member.crc) : std::nullopt);
      } else {
        reader.skip();
      }

      continue;
    }

    std::string normalized(actualName);

    std::ranges::replace(normalized, '\\', '/');

    if (normalized != name) {
      invalid("RAR indexed page name changed");
    }

    reader.checkOutput(bytes);

    std::vector<std::uint8_t> output(static_cast<std::size_t>(bytes));

    const auto &member = index.members[current];

    reader.data(bytes, &output, member.hasCrc ? std::optional(member.crc) : std::nullopt);

    return output;
  }

  invalid("RAR indexed page is missing");
}
} // namespace reader::formats
