// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace reader::detail {
// Internal native operation used by LibraryStore and its fault/recovery fixtures.
// Construction acquires source and parent ownership. Explicit copy/publication/cleanup
// methods mutate only their owned files; destructors close handles without deleting files.
class LibraryFileMove {
public:
  LibraryFileMove(std::filesystem::path source, std::filesystem::path destination, bool allowCrossVolume = false);
  ~LibraryFileMove();
  LibraryFileMove(const LibraryFileMove &) = delete;
  LibraryFileMove &operator=(const LibraryFileMove &) = delete;
  const std::string &identity() const noexcept;
  void perform();
  bool hasMoved() const noexcept;
  bool crossVolume() const noexcept;
  const std::string &fileKey() const noexcept;
  static std::unique_ptr<LibraryFileMove> createTemporary(const std::filesystem::path &path);
  bool copyChunkTo(LibraryFileMove &temporary, std::stop_token stop);
  void copyTo(LibraryFileMove &temporary, std::stop_token stop);
  bool sameBytes(LibraryFileMove &other, std::stop_token stop);
  void publishTo(const std::filesystem::path &destination);
  void requireUnnamedStream() const;
  void eraseOwned(std::string_view expectedKey, bool requireVersion = true);

private:
  LibraryFileMove() = default;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// A token contains native volume/file identity, size and last-write version.
// Missing returns nullopt; symlinks, non-files and genuine inspection failures throw.
std::optional<std::string> libraryFileIdentity(const std::filesystem::path &path);
std::optional<std::string> libraryFileKey(const std::filesystem::path &path);
std::filesystem::path libraryMoveDestination(const std::filesystem::path &requested);
bool libraryCaseOnlyRename(const std::filesystem::path &source, const std::filesystem::path &destination);
bool libraryExactFileName(const std::filesystem::path &path);
} // namespace reader::detail
