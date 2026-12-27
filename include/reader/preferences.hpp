// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "book_style.hpp"
#include "graphic_font.hpp"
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

/** @brief Width policy for reading text. */
enum class ReadingWidthMode {
  COLUMN,    ///< Use the configured reading column width.
  FULL_WIDTH ///< Use the available reading pane width.
};

/** @brief Width and wrapping policy for source text. */
enum class SourceWidthMode {
  COLUMN,     ///< Use the configured column width.
  FULL_WIDTH, ///< Wrap to the available source pane width.
  NO_WRAP     ///< Do not wrap source lines.
};

/** @brief Global document display choices. */
struct DocumentViewPreferences {
  bool sourceLineNumbers{};  ///< Show physical line numbers in source views.
  bool readingFocusMarker{}; ///< Show the reading focus marker.

  ReadingWidthMode readingWidth{ReadingWidthMode::COLUMN};  ///< Reading pane width policy.
  SourceWidthMode sourceWidth{SourceWidthMode::FULL_WIDTH}; ///< Source pane width and wrapping policy.

  GraphicFont formulaFont{GraphicFont::SERIF}; ///< Face for math blocks and mathematical plot titles.
  GraphicFont labelFont{GraphicFont::SERIF};   ///< Face for diagram labels, plot axes and ordinary captions.

  /** @param other Choices to compare.
   * @return True when all display choices match.
   */
  bool operator==(const DocumentViewPreferences &other) const = default;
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
   * @throws ReaderError If a width/font choice is invalid or atomic replacement fails; the previous file is preserved.
   */
  void save(DocumentViewPreferences preferences) const;

private:
  std::filesystem::path directory_;
};

/** @brief Global book typography choices in a separate atomic file.
 * Callers serialize writes; loading does not create state.
 */
class BookStylePreferenceStore {
public:
  /** @param directory State directory; empty selects the normal per-user directory. */
  explicit BookStylePreferenceStore(std::filesystem::path directory = {});

  /** @return Stored choices, or nullopt when the file is absent.
   * @throws ReaderError If file I/O, XML shape or bounded values are invalid.
   */
  [[nodiscard]] std::optional<BookStylePreferences> load() const;

  /** @param preferences Choices to persist atomically.
   * @throws ReaderError If a choice is invalid or atomic replacement fails; the previous file is preserved.
   */
  void save(BookStylePreferences preferences) const;

private:
  std::filesystem::path directory_;
};
} // namespace reader
