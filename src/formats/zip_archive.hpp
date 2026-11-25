// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "internal.hpp"
#include <map>
#include <miniz.h>

namespace reader::formats {
// Owns the immutable ZIP buffer and reader state. Not copyable or movable;
// returned member bytes/name lists own their storage. No extraction to disk.
class ZipArchive {
public:
  ZipArchive(Bytes input, const Limits &limits) : input(std::move(input)) {
    if (!mz_zip_reader_init_mem(&zip, this->input.data(), this->input.size(), 0)) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid ZIP container");
    }

    try {
      std::size_t total{};

      for (mz_uint index = 0; index < mz_zip_reader_get_num_files(&zip); ++index) {
        mz_zip_archive_file_stat stat{};

        if (!mz_zip_reader_file_stat(&zip, index, &stat))
          throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid ZIP directory entry");

        if (mz_zip_reader_is_file_encrypted(&zip, index))
          throw ReaderError(ErrorCode::UNSUPPORTED_DRM, "Encrypted ZIP content is unsupported");

        requireSize(static_cast<std::size_t>(stat.m_uncomp_size), limits.maxExpandedBytes - total,
                    "Expanded ZIP content");

        total += static_cast<std::size_t>(stat.m_uncomp_size);

        if (mz_zip_reader_is_file_a_directory(&zip, index))
          continue;

        const auto size = mz_zip_reader_get_filename(&zip, index, nullptr, 0);

        requireSize(size, limits.maxExpandedBytes, "ZIP entry name");

        std::string name(size, '\0');

        if (size == 0 || mz_zip_reader_get_filename(&zip, index, name.data(), size) != size)
          throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid ZIP entry name");

        name.pop_back();

        // ZipArchive member names are literal, not percent-encoded URI references.
        if (name.empty() || name.front() == '/' || name.find('\\') != std::string::npos ||
            name.find(':') != std::string::npos || name.find('\0') != std::string::npos) {
          throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Unsafe ZIP entry name");
        }

        std::string escapedName;

        for (const auto ch : name) {
          if (ch == '%')
            escapedName += "%25";
          else if (ch == '#')
            escapedName += "%23";
          else if (ch == '?')
            escapedName += "%3F";
          else
            escapedName += ch;
        }

        const auto canonical = resolvePath({}, escapedName);

        if (canonical != name || !entries.emplace(name, index).second)
          throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Ambiguous or unsafe ZIP entry name");
      }
    } catch (...) {
      mz_zip_reader_end(&zip);
      throw;
    }
  }

  ~ZipArchive() {
    mz_zip_reader_end(&zip);
  }

  ZipArchive(const ZipArchive &) = delete;
  ZipArchive &operator=(const ZipArchive &) = delete;

  std::size_t size() const noexcept {
    return entries.size();
  }

  bool contains(std::string_view name) const {
    return entries.contains(std::string(name));
  }

  Bytes read(std::string_view name, std::size_t cap) {
    const auto found = entries.find(std::string(name));

    if (found == entries.end())
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "ZIP member is missing: " + std::string(name));

    mz_zip_archive_file_stat stat{};

    if (!mz_zip_reader_file_stat(&zip, found->second, &stat))
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid ZIP member");

    requireSize(static_cast<std::size_t>(stat.m_uncomp_size), cap, "ZIP member");

    Bytes result(static_cast<std::size_t>(stat.m_uncomp_size));

    if (!mz_zip_reader_extract_to_mem(&zip, found->second, result.data(), result.size(), 0))
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "ZIP decompression or CRC verification failed");

    return result;
  }

  std::vector<std::string> names() const {
    std::vector<std::string> result;

    for (const auto &[name, index] : entries) {
      (void)index;
      result.push_back(name);
    }

    return result;
  }

private:
  Bytes input;
  mz_zip_archive zip{};
  std::map<std::string, mz_uint> entries;
};

} // namespace reader::formats
