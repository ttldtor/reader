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

/** @brief Global document display choices. */
struct DocumentViewPreferences {
  bool sourceLineNumbers{};  ///< Show physical line numbers in source views.
  bool readingFocusMarker{}; ///< Show the reading focus marker.

  /** @return True when both display choices match. */
  bool operator==(const DocumentViewPreferences &) const = default;
};

/** @brief Global document display choices in a separate atomic file.
 * Callers serialize writes; loading does not create state.
 */
class DocumentViewPreferenceStore {
public:
  /** @param directory State directory; empty selects the normal per-user directory. */
  explicit DocumentViewPreferenceStore(std::filesystem::path directory = {});

  /** @return Stored choices, or nullopt when the file is absent.
   * @throws ReaderError If file I/O, XML shape or its bounded values are invalid.
   */
  [[nodiscard]] std::optional<DocumentViewPreferences> load() const;

  /** @param preferences Choices to persist atomically.
   * @throws ReaderError If atomic replacement fails; the previous file is preserved.
   */
  void save(DocumentViewPreferences preferences) const;

private:
  std::filesystem::path directory_;
};
} // namespace reader
