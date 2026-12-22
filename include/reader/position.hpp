// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "layout.hpp"
#include "page_view.hpp"
#include <filesystem>
#include <optional>

namespace reader {
/** @brief Logical per-book position, independent of terminal dimensions. */
struct ReadingPosition {
  Anchor anchor;                        ///< Source block/fraction fallback for legacy positions and image blocks.
  Alignment alignment{Alignment::LEFT}; ///< Reader paragraph preference.
  int columns{90};                      ///< Preferred maximum reading width.
  bool images{true};                    ///< Whether to show raster illustrations.
  std::string pageId;                   ///< Stable relative comic page name; empty for text documents.
  PageViewSettings pageView;            ///< Comic fit, zoom and pixel pan intent.
  std::uint64_t comicFingerprint{};     ///< Index identity used to reject a changed comic manifest.
  std::optional<std::uint64_t>
    textByteOffset; ///< Canonical paragraph UTF-8 byte mark; provider validates the grapheme boundary.
  std::optional<std::uint64_t>
    sourceByteOffset; ///< Original-file byte mark for bounded text; mutually exclusive with textByteOffset and pageId.
  std::optional<std::uint32_t> generatedImageFraction; ///< Generated paragraph graphic position, 0..65536 inclusive.
};

/** @brief Owning small per-book local position store; no network or implicit terminal I/O. */
class PositionStore {
public:
  /** @param directory Explicit state directory; empty selects the native per-user Reader directory. */
  explicit PositionStore(std::filesystem::path directory = {});
  /** @param book Existing local book. @return Verified position or nullopt for missing/stale/corrupt data.
   * Throws ReaderError for genuine filesystem failures; no directories are created by load.
   */
  std::optional<ReadingPosition> load(const std::filesystem::path &book) const;
  /** @param book Existing local book. @param position Bounded finite logical values.
   * Atomically replace only this book's state after a successful complete write.
   * Throws ReaderError on failure and preserves the previous valid state.
   */
  void save(const std::filesystem::path &book, const ReadingPosition &position) const;
  /** @return State root, useful for diagnostics and --state-dir documentation. */
  const std::filesystem::path &directory() const noexcept;

private:
  std::filesystem::path directory_;
};
} // namespace reader
