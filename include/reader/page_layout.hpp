// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <filesystem>
#include <optional>
#include <string_view>

namespace reader {
/** @brief Requested reading arrangement, independent of temporary viewport size. */
enum class PageLayout {
  ONE_PAGE, ///< One flowing text viewport or one fixed page.
  TWO_PAGES ///< Two consecutive text columns or adjacent fixed pages when space permits.
};

/** @brief Stable persistence name for a valid layout.
 * @param layout Requested arrangement.
 * @return one-page or two-pages; an invalid enum returns an empty view.
 */
std::string_view pageLayoutName(PageLayout layout) noexcept;

/** @brief Parse one stable layout name without file or terminal access.
 * @param name Exact lowercase persistence name.
 * @return Recognized layout, or nullopt for unknown input.
 */
std::optional<PageLayout> parsePageLayout(std::string_view name) noexcept;

/** @brief Global requested arrangement in a separate atomic preference file.
 * Callers serialize writes. The stored choice is not changed by narrow-window
 * fallback, opening a different book, or changing the theme or keymap.
 */
class PageLayoutPreferenceStore {
public:
  /** @brief Resolve a preference root without creating it.
   * @param directory Explicit state directory; empty uses Reader's per-user state root.
   */
  explicit PageLayoutPreferenceStore(std::filesystem::path directory = {});

  /** @brief Read the bounded selection without creating a directory or file.
   * @return Saved layout, or nullopt when its file is absent.
   * @throws ReaderError If file I/O, XML shape or its bounded values are invalid.
   */
  std::optional<PageLayout> load() const;

  /** @brief Atomically replace only the requested layout selection.
   * @param layout Valid one-page or two-pages choice.
   * @throws ReaderError On invalid input or failed I/O; the previous file is preserved.
   */
  void save(PageLayout layout) const;

private:
  std::filesystem::path directory_;
};
} // namespace reader
