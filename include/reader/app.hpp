// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "djvu.hpp"
#include "keymap.hpp"
#include "pdf.hpp"
#include "position.hpp"
#include "syntax.hpp"
#include "theme.hpp"
#include <optional>

namespace reader {
inline constexpr int MAX_COMIC_WHEEL_LINES = 20; ///< Largest configurable comic wheel step in cell rows.

/** @brief Native session preferences; command-line values override restored preferences. */
struct ReaderOptions {
  std::filesystem::path book;                      ///< Local input book.
  std::optional<PixelSize> cell;                   ///< Explicit graphic cell override.
  std::optional<int> columns;                      ///< Preferred maximum line width, 10..200.
  std::optional<Alignment> alignment;              ///< Paragraph alignment preference.
  SyntaxOptions syntax;                            ///< Author-first code highlighting and heuristic fallback.
  std::optional<ThemeMode> theme;                  ///< Session override; otherwise saved preference or AUTO.
  std::optional<KeymapProfile> keymap;             ///< Session profile; bypasses the implicit keymap file.
  std::filesystem::path keymapFile;                ///< Explicit configuration file; mutually exclusive with keymap.
  std::string opds;                                ///< Explicit OPDS root to load; implies the library UI.
  std::filesystem::path downloadDirectory;         ///< Explicit acquired-book directory; empty uses state/downloads.
  bool library{};                                  ///< Start in the library; BOOK may be omitted.
  std::vector<std::filesystem::path> libraryRoots; ///< Explicit folders to add and scan, at most eight.
  bool images{true};                               ///< False explicitly disables image output.
  std::size_t memoryMiB{512};                      ///< Aggregate SDK/document/image admission in MiB; not process RSS.
  std::size_t pageCacheMiB{128};                   ///< Resident comic RGB budget in MiB, including pinned images.
  std::size_t pageMiB{32};                         ///< Maximum encoded bytes for one comic page in MiB.
  bool state{true};                                ///< Read/write positions, recent books and global preferences.
  std::filesystem::path stateDirectory;            ///< Empty selects the per-user default.
  LoadOptions load;                                ///< Standalone text decoding/paragraph policy for this session.
  int comicWheelLines{1}; ///< Positive cell rows per wheel notch, at most MAX_COMIC_WHEEL_LINES.
  PdfOptions pdf{};       ///< Native PDF rasterization and input limits.
  DjvuOptions djvu{};     ///< Native DjVu input and decoder limits.
};

/** @param options Validated local book/session preferences. @return Zero after orderly shutdown.
 * Throws ReaderError on setup or session failure; does not create desktop windows.
 */
int runReader(const ReaderOptions &options);
} // namespace reader
