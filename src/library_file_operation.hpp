// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace reader::detail {
// Internal native operation used by LibraryStore and its fault/recovery fixtures.
// Construction acquires source and parent ownership; perform() alone changes a file.
class LibraryFileMove {
public:
  LibraryFileMove(std::filesystem::path source, std::filesystem::path destination);
  ~LibraryFileMove();
  LibraryFileMove(const LibraryFileMove &) = delete;
  LibraryFileMove &operator=(const LibraryFileMove &) = delete;
  const std::string &identity() const noexcept;
  void perform();
  bool hasMoved() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// A token contains native volume/file identity, size and last-write version.
// Missing returns nullopt; symlinks, non-files and genuine inspection failures throw.
std::optional<std::string> libraryFileIdentity(const std::filesystem::path &path);
std::filesystem::path libraryMoveDestination(const std::filesystem::path &requested);
bool libraryCaseOnlyRename(const std::filesystem::path &source, const std::filesystem::path &destination);
bool libraryExactFileName(const std::filesystem::path &path);
} // namespace reader::detail
