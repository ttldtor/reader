// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "source_probe.hpp"
#include "reader/document.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <miniz.h>
#include <string>

namespace reader::formats {
namespace {
constexpr std::size_t IO_CHUNK_BYTES = 64 * 1024;

[[noreturn]] void probeError(ErrorCode code, const char *message) {
  throw ReaderError(code, message);
}

struct alignas(std::max_align_t) Allocation {
  std::size_t bytes;
};

// The probe reads the central directory, never all archived images. Miniz's
// allocation callbacks also charge the transient overlap during reallocation.
class ZipProbe {
public:
  ZipProbe(const std::filesystem::path &path, std::size_t limit) : limit_(limit) {
    stream_.open(path, std::ios::binary);
    if (!stream_) {
      probeError(ErrorCode::IO_ERROR, "Cannot open source for format detection");
    }
    stream_.seekg(0, std::ios::end);
    const auto end = stream_.tellg();
    if (end < 0) {
      probeError(ErrorCode::IO_ERROR, "Cannot size source for format detection");
    }
    bytes_ = static_cast<mz_uint64>(end);
    zip_.m_pAlloc = allocate;
    zip_.m_pFree = release;
    zip_.m_pRealloc = reallocate;
    zip_.m_pAlloc_opaque = this;
    zip_.m_pRead = read;
    zip_.m_pIO_opaque = this;
    opened_ = mz_zip_reader_init(&zip_, bytes_, 0) != 0;
    try {
      check();
    } catch (...) {
      if (opened_) {
        mz_zip_reader_end(&zip_);
      }
      throw;
    }
  }

  ~ZipProbe() {
    if (opened_) {
      mz_zip_reader_end(&zip_);
    }
  }

  ZipProbe(const ZipProbe &) = delete;
  ZipProbe &operator=(const ZipProbe &) = delete;

  SourceFormat classify(std::size_t maxEntries, std::size_t maxMarkerBytes) {
    if (!opened_) {
      return SourceFormat::UNKNOWN;
    }
    const auto count = mz_zip_reader_get_num_files(&zip_);
    if (count > maxEntries) {
      probeError(ErrorCode::LIMIT_EXCEEDED, "Format detection exceeds the archive entry limit");
    }

    bool epub{}, officeTypes{}, word{}, wordMime{}, odt{}, fb2{}, image{};
    for (mz_uint index = 0; index < count; ++index) {
      if (mz_zip_reader_is_file_a_directory(&zip_, index)) {
        continue;
      }
      const auto size = mz_zip_reader_get_filename(&zip_, index, nullptr, 0);
      if (!size || size > limit_ - std::min(used_, limit_)) {
        probeError(ErrorCode::LIMIT_EXCEEDED, "Format detection exceeds the archive name limit");
      }
      Charge nameCharge(*this, size);
      std::string name(size, '\0');
      if (mz_zip_reader_get_filename(&zip_, index, name.data(), size) != size) {
        return SourceFormat::UNKNOWN;
      }
      name.pop_back();
      epub |= name == "META-INF/container.xml";
      if (name == "[Content_Types].xml") {
        officeTypes = true;
        if (mz_zip_reader_is_file_encrypted(&zip_, index)) {
          probeError(ErrorCode::UNSUPPORTED_DRM, "Encrypted ZIP package marker is unsupported");
        }
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&zip_, index, &stat)) {
          return SourceFormat::UNKNOWN;
        }
        if (stat.m_uncomp_size > std::numeric_limits<std::size_t>::max()) {
          probeError(ErrorCode::LIMIT_EXCEEDED, "Office format marker exceeds the platform size limit");
        }
        if (stat.m_uncomp_size > maxMarkerBytes) {
          probeError(ErrorCode::LIMIT_EXCEEDED, "Office format marker exceeds the expanded content limit");
        }
        Charge typesCharge(*this, static_cast<std::size_t>(stat.m_uncomp_size));
        std::string types(static_cast<std::size_t>(stat.m_uncomp_size), '\0');
        if (!mz_zip_reader_extract_to_mem(&zip_, index, types.data(), types.size(), 0)) {
          check();
          probeError(ErrorCode::INVALID_DOCUMENT, "ZIP package marker cannot be decoded or fails CRC validation");
        }
        wordMime = types.find("wordprocessingml.document.main+xml") != std::string::npos;
        check();
      }
      word |= name == "word/document.xml";
      // ODT requires its MIME marker, not just a generic content.xml member.
      if (name == "mimetype" && !mz_zip_reader_is_file_encrypted(&zip_, index)) {
        mz_zip_archive_file_stat stat{};
        std::array<char, 128> mime{};
        if (!mz_zip_reader_file_stat(&zip_, index, &stat)) {
          probeError(ErrorCode::INVALID_DOCUMENT, "Invalid ZIP MIME marker");
        }
        if (stat.m_uncomp_size <= mime.size() && stat.m_uncomp_size > maxMarkerBytes) {
          probeError(ErrorCode::LIMIT_EXCEEDED, "MIME marker exceeds the expanded content limit");
        }
        if (stat.m_uncomp_size <= mime.size() &&
            mz_zip_reader_extract_to_mem(&zip_, index, mime.data(), mime.size(), 0)) {
          const std::string_view value(mime.data(), static_cast<std::size_t>(stat.m_uncomp_size));
          epub |= value == "application/epub+zip";
          odt |= value == "application/vnd.oasis.opendocument.text";
        }
        check();
      }
      const auto dot = name.find_last_of('.');
      const auto suffix = dot == std::string::npos ? std::string_view{} : std::string_view(name).substr(dot);
      const auto matches = [&](std::string_view expected) {
        return std::ranges::equal(suffix, expected, [](unsigned char actual, char desired) {
          return (actual >= 'A' && actual <= 'Z' ? actual + ('a' - 'A') : actual) == desired;
        });
      };
      fb2 |= matches(".fb2");
      image |= matches(".png") || matches(".jpg") || matches(".jpeg") || matches(".gif") || matches(".bmp");
    }

    if (epub) {
      return SourceFormat::EPUB;
    }
    if (officeTypes && (word || wordMime)) {
      return SourceFormat::DOCX;
    }
    if (odt) {
      return SourceFormat::ODT;
    }
    if (officeTypes) {
      return SourceFormat::ZIP_PACKAGE;
    }
    if (fb2) {
      return SourceFormat::FB2_ZIP;
    }

    return image ? SourceFormat::ZIP_COMIC : SourceFormat::UNKNOWN;
  }

private:
  class Charge {
  public:
    Charge(ZipProbe &owner, std::size_t bytes) : owner_(owner), bytes_(bytes) {
      if (bytes > owner.limit_ - std::min(owner.used_, owner.limit_)) {
        probeError(ErrorCode::LIMIT_EXCEEDED, "Format marker exceeds the ZIP metadata limit");
      }
      owner.used_ += bytes;
    }

    ~Charge() {
      owner_.used_ -= bytes_;
    }

    Charge(const Charge &) = delete;
    Charge &operator=(const Charge &) = delete;

  private:
    ZipProbe &owner_;
    std::size_t bytes_;
  };

  void check() const {
    if (exceeded_) {
      probeError(ErrorCode::LIMIT_EXCEEDED, "Format detection exceeds the ZIP metadata limit");
    }
    if (noMemory_) {
      throw std::bad_alloc{};
    }
    if (ioFailed_) {
      probeError(ErrorCode::IO_ERROR, "Cannot read source during format detection");
    }
  }

  static void *allocate(void *opaque, std::size_t count, std::size_t size) noexcept {
    auto &self = *static_cast<ZipProbe *>(opaque);
    if (size && count > std::numeric_limits<std::size_t>::max() / size) {
      self.exceeded_ = true;
      return nullptr;
    }
    const auto bytes = count * size;
    if (bytes > self.limit_ - std::min(self.used_, self.limit_) ||
        bytes > std::numeric_limits<std::size_t>::max() - sizeof(Allocation)) {
      self.exceeded_ = true;
      return nullptr;
    }
    auto *allocation = static_cast<Allocation *>(std::malloc(sizeof(Allocation) + bytes));
    if (!allocation) {
      self.noMemory_ = true;
      return nullptr;
    }
    allocation->bytes = bytes;
    self.used_ += bytes;
    return allocation + 1;
  }

  static void release(void *opaque, void *address) noexcept {
    if (address) {
      auto &self = *static_cast<ZipProbe *>(opaque);
      auto *allocation = static_cast<Allocation *>(address) - 1;
      self.used_ -= allocation->bytes;
      std::free(allocation);
    }
  }

  static void *reallocate(void *opaque, void *address, std::size_t count, std::size_t size) noexcept {
    if (!address) {
      return allocate(opaque, count, size);
    }
    const auto previous = static_cast<Allocation *>(address) - 1;
    auto *replacement = allocate(opaque, count, size);
    if (replacement) {
      std::memcpy(replacement, address, std::min(previous->bytes, count * size));
      release(opaque, address);
    }
    return replacement;
  }

  static std::size_t read(void *opaque, mz_uint64 offset, void *buffer, std::size_t bytes) noexcept {
    auto &self = *static_cast<ZipProbe *>(opaque);
    if (offset > self.bytes_ || bytes > self.bytes_ - offset ||
        offset > static_cast<mz_uint64>(std::numeric_limits<std::streamoff>::max())) {
      self.ioFailed_ = true;
      return 0;
    }
    try {
      self.stream_.clear();
      self.stream_.seekg(static_cast<std::streamoff>(offset));
      std::size_t done{};
      while (done < bytes && self.stream_) {
        const auto amount = std::min(IO_CHUNK_BYTES, bytes - done);
        self.stream_.read(static_cast<char *>(buffer) + done, static_cast<std::streamsize>(amount));
        done += static_cast<std::size_t>(self.stream_.gcount());
      }
      self.ioFailed_ |= done != bytes;
      return done;
    } catch (const std::bad_alloc &) {
      self.noMemory_ = true;
    } catch (...) {
      self.ioFailed_ = true;
    }
    return 0;
  }

  std::ifstream stream_;
  mz_zip_archive zip_{};
  mz_uint64 bytes_{};
  std::size_t limit_{}, used_{};
  bool opened_{}, exceeded_{}, noMemory_{}, ioFailed_{};
};
} // namespace

SourceFormat detectSource(const std::filesystem::path &path, std::size_t maxEntries, std::size_t maxIndexBytes,
                          std::size_t maxMarkerBytes, std::size_t maxHeaderBytes) {
  if (!maxEntries || !maxIndexBytes || !maxHeaderBytes) {
    probeError(ErrorCode::LIMIT_EXCEEDED, "Format detection limits must be positive");
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    probeError(ErrorCode::IO_ERROR, "Cannot open source for format detection");
  }
  std::array<char, PROBE_MAX_HEADER_BYTES> buffer{};
  input.read(buffer.data(), static_cast<std::streamsize>(std::min(buffer.size(), maxHeaderBytes)));
  if (input.bad()) {
    probeError(ErrorCode::IO_ERROR, "Cannot read source signature");
  }
  auto header = std::string_view(buffer.data(), static_cast<std::size_t>(input.gcount()));
  if (header.size() >= 16 && header.starts_with("AT&TFORM")) {
    const auto type = header.substr(12, 4);

    if (type == "DJVU" || type == "DJVM" || type == "PM44" || type == "BM44") {
      return SourceFormat::DJVU;
    }
  }

  if (header.starts_with("%PDF-") && header.size() >= 8 && (header[5] == '1' || header[5] == '2') && header[6] == '.' &&
      header[7] >= '0' && header[7] <= '9') {
    return SourceFormat::PDF;
  }

  if (header.starts_with(std::string_view("\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8))) {
    return SourceFormat::COMPOUND_FILE;
  }

  if (header.starts_with("ITSF")) {
    return SourceFormat::CHM;
  }

  if (header.starts_with(std::string_view("7z\xbc\xaf\x27\x1c", 6))) {
    return SourceFormat::SEVEN_ZIP_COMIC;
  }

  if (header.starts_with(std::string_view("Rar!\x1a\x07\x00", 7)) ||
      header.starts_with(std::string_view("Rar!\x1a\x07\x01\x00", 8))) {
    return SourceFormat::RAR_COMIC;
  }
  if (header.starts_with(std::string_view("PK\x03\x04", 4)) || header.starts_with(std::string_view("PK\x05\x06", 4)) ||
      header.starts_with(std::string_view("PK\x07\x08", 4))) {
    ZipProbe zip(path, maxIndexBytes);
    return zip.classify(maxEntries, maxMarkerBytes);
  }
  if (header.size() >= 68 && header.substr(60, 8) == "BOOKMOBI") {
    return SourceFormat::MOBI;
  }
  if (header.starts_with("{\\rtf")) {
    return SourceFormat::RTF;
  }
  if (header.starts_with(std::string_view("\xef\xbb\xbf", 3))) {
    header.remove_prefix(3);
  }
  const auto first = header.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) {
    return SourceFormat::UNKNOWN;
  }
  header.remove_prefix(first);
  // A root opening tag is a hint; XML validity remains the format parser's job.
  if (header.starts_with("<?xml")) {
    const auto end = header.find("?>");
    if (end == std::string_view::npos) {
      return SourceFormat::UNKNOWN;
    }
    header.remove_prefix(end + 2);
    const auto root = header.find_first_not_of(" \t\r\n");
    if (root != std::string_view::npos) {
      header.remove_prefix(root);
    }
  }
  if (header.starts_with("<")) {
    const auto end = header.find_first_of(" \t\r\n/>", 1);
    auto tag = header.substr(1, end == std::string_view::npos ? end : end - 1);
    const auto colon = tag.find(':');
    if (colon != std::string_view::npos) {
      tag.remove_prefix(colon + 1);
    }
    if (end != std::string_view::npos && tag == "FictionBook") {
      return SourceFormat::FB2;
    }
  }
  return SourceFormat::UNKNOWN;
}
} // namespace reader::formats
