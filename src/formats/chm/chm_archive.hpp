// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace reader::formats::chm {
/** @brief Explicit bounds for the borrowed CHM container and owned directory/cache. */
struct ArchiveLimits {
  std::uint64_t maxInputBytes{64ULL * 1024 * 1024};     ///< Maximum entire borrowed file size in bytes.
  std::uint64_t maxExpandedBytes{128ULL * 1024 * 1024}; ///< Maximum owning section-1 cache in bytes.
  std::uint64_t maxEntries{100000};                     ///< Maximum number of PMGL directory entries.
  std::uint64_t maxIndexBytes{64ULL * 1024 * 1024};     ///< Directory and logical retained-index byte bounds.
  /** @brief Cumulative index/metadata/lookup budget; LZX separately receives the same bound. */
  std::uint64_t maxWorkUnits{512ULL * 1024 * 1024};
};

/** @brief An owning internal resource name and a range within its CHM storage section. */
struct Entry {
  std::string name;        ///< Root-normalized UTF-8 path; ::DataSpace metadata remains literal.
  std::uint32_t section{}; ///< 0 is borrowed input; 1 is the lazy owning LZX cache.
  std::uint64_t offset{};  ///< Byte offset relative to the selected storage section.
  std::uint64_t length{};  ///< Resource byte length.
};

/**
 * @brief Bounded native ITSF directory and lazy LZX storage reader, without filesystem or network access.
 * The input must remain unchanged and outlive this non-copyable, non-movable archive and every section-0 view.
 * Directory/cache views remain valid until destruction. A single instance is not safe for concurrent lookups or reads.
 * Lookup folds ASCII case only; other UTF-8 bytes preserve identity. Dot-dot path segments are rejected.
 */
class ChmArchive {
public:
  /**
   * @param input Borrowed complete ITSF v2/v3 file, retained until destruction without copying its bytes.
   * @param limits Explicit allocation/admission and work limits; zero denies positive resource use.
   * @throws ReaderError for malformed/unsupported headers, ambiguous paths or limits; std::bad_alloc is unchanged.
   */
  explicit ChmArchive(std::span<const std::uint8_t> input, ArchiveLimits limits = {});
  ChmArchive(const ChmArchive &) = delete;
  ChmArchive &operator=(const ChmArchive &) = delete;
  ChmArchive(ChmArchive &&) = delete;
  ChmArchive &operator=(ChmArchive &&) = delete;

  /** @return Borrowed immutable directory entries, valid until archive destruction. */
  std::span<const Entry> entries() const noexcept;

  /**
   * @param name Borrowed internal path; metadata names are literal.
   * @return Whether its normalized key exists. Invalid names and exhausted cumulative lookup work throw ReaderError.
   */
  bool contains(std::string_view name) const;

  /**
   * @param name Borrowed internal path, root-normalized and ASCII-case folded for lookup.
   * @return Immutable bytes valid until archive destruction; section 0 also requires the original input lifetime.
   * The first section-1 call builds the complete bounded cache atomically. Failure publishes no partial cache.
   * Throws ReaderError for missing, malformed or unsupported resources and limits; std::bad_alloc is unchanged.
   */
  std::span<const std::uint8_t> read(std::string_view name);

  /** @return The Windows language identifier declared by the ITSF header. */
  std::uint32_t languageId() const noexcept;

private:
  struct Lookup {
    std::string key;
    std::size_t index{};
  };

  std::size_t findEntry(std::string_view name) const;
  std::span<const std::uint8_t> readPlain(const Entry &entry) const;
  void loadCompressed();

  std::span<const std::uint8_t> input_;
  ArchiveLimits limits_;
  mutable std::uint64_t metadataWorkRemaining_{};
  std::vector<Entry> entries_;
  std::vector<Lookup> lookup_;
  std::vector<std::byte> cache_;
  std::uint64_t contentOffset_{};
  std::uint32_t languageId_{};
  bool cacheReady_{};
};
} // namespace reader::formats::chm