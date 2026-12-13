// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "theme.hpp"
#include <filesystem>
#include <optional>

namespace reader {
/** @brief Global appearance preference stored independently of individual books.
 * File access is synchronous; callers serialize concurrent writes. Invalid or
 * unreadable files and failed atomic replacement throw ReaderError.
 */
class ThemePreferenceStore {
public:
  /** @param directory State directory; empty selects the normal per-user directory. */
  explicit ThemePreferenceStore(std::filesystem::path directory = {});

  /** @return Stored mode, or nullopt when the preference file does not exist. */
  [[nodiscard]] std::optional<ThemeMode> load() const;

  /** @param mode Valid appearance mode to persist atomically. */
  void save(ThemeMode mode) const;

  /** @return Owning store's resolved state directory. */
  [[nodiscard]] const std::filesystem::path &directory() const noexcept;

private:
  std::filesystem::path directory_;
};
} // namespace reader
