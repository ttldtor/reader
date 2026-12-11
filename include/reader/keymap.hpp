// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <portals/shortcut.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace reader {
/** @brief Built-in navigation and command key families. */
enum class KeymapProfile {
  STANDARD, ///< Function keys and conventional navigation.
  VIM,      ///< Standard navigation plus case-sensitive Vim strokes.
  EMACS     ///< Standard navigation plus Emacs strokes and prefixes.
};

/** @param text Exact lowercase profile name. @return Profile, or nullopt for an unknown name. */
std::optional<KeymapProfile> parseKeymapProfile(std::string_view text) noexcept;
/** @param profile Built-in profile. @return Stable lowercase persistence name. */
std::string_view keymapProfileName(KeymapProfile profile) noexcept;

/** @brief Focus eligibility; GLOBAL excludes navigation bindings while editing. */
enum class KeymapContext {
  GLOBAL,  ///< Only global commands are eligible.
  READING, ///< Global and reading commands are eligible.
  LIST     ///< Global and list commands are eligible.
};

/** @brief Owning dispatch result, independent of the keymap lifetime. */
struct KeymapMatch {
  bool consumed{};     ///< True for a command, pending prefix or cancelled prefix.
  std::string command; ///< Completed command ID, empty when no action should run.
};

/** @brief Owning, synchronous keymap; no UI callbacks, timers, threads or file writes.
 * Calls must be serialized by the owner. Prefixes expire before the next input;
 * expiration never invokes a delayed action. The host resets on focus, viewport
 * and lifecycle changes that are not represented by an InputEvent.
 */
class ReaderKeymap {
public:
  /** @param profile Built-in profile to copy; invalid enum values throw ReaderError. */
  explicit ReaderKeymap(KeymapProfile profile = KeymapProfile::STANDARD);

  /** @param other Owning map and pending prefix to copy; allocations may throw. */
  ReaderKeymap(const ReaderKeymap &other) = default;
  /** @param other Owning map to transfer; empty debug-vector construction may throw. */
  ReaderKeymap(ReaderKeymap &&other);
  /** @param other Owning map and pending prefix to copy atomically.
   * @return This map; unchanged if allocation fails.
   */
  ReaderKeymap &operator=(const ReaderKeymap &other);
  /** @param other Owning map whose complete state is exchanged with this map.
   * @return This map; no allocation or debug-vector move is performed.
   */
  ReaderKeymap &operator=(ReaderKeymap &&other) noexcept;

  /** @param path XML configuration read synchronously, at most 64 KiB.
   * @return Fully validated owning keymap. Invalid input throws ReaderError;
   * allocation failures propagate. No existing keymap is modified on failure.
   */
  static ReaderKeymap load(const std::filesystem::path &path);

  /** @return Built-in profile underlying the effective overrides. */
  [[nodiscard]] KeymapProfile profile() const noexcept;

  /** @param command Command ID; read is an alias for commands.
   * @param context Effective focus eligibility.
   * @return Effective alternatives separated by " / "; empty when unbound.
   */
  [[nodiscard]] std::string label(std::string_view command, KeymapContext context = KeymapContext::READING) const;

  /** @param event Borrowed event, retained only for this call.
   * @param context Current focus eligibility; changing it cancels pending input.
   * @param now Monotonic time used for prefix expiration, in steady-clock units.
   * @return Owning dispatch result. RELEASE is ignored; REPEAT never advances
   * sequences or executes non-navigation commands. Non-key events cancel prefixes
   * and remain unhandled. Allocation failures propagate without invoking commands.
   */
  KeymapMatch feed(const portals::InputEvent &event, KeymapContext context,
                   std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

  /** @brief Cancel pending input without executing a command or allocating. */
  void reset() noexcept;

private:
  struct Stroke {
    portals::Shortcut shortcut;
    bool literal{};
  };

  struct Alternative {
    Alternative();
    Alternative(const Alternative &other) = default;
    Alternative(Alternative &&other);
    Alternative &operator=(const Alternative &other) = default;
    Alternative &operator=(Alternative &&other) noexcept;
    std::vector<Stroke> strokes;
    std::string label;
  };

  struct Binding {
    Binding();
    Binding(const Binding &other) = default;
    Binding(Binding &&other);
    Binding &operator=(const Binding &other) = default;
    Binding &operator=(Binding &&other) noexcept;
    std::string command;
    KeymapContext context{};
    std::vector<Alternative> alternatives;
  };

  static void parseKeys(std::string_view keys, std::vector<Alternative> &result);
  static bool overlaps(const Stroke &first, const Stroke &second) noexcept;
  static bool matches(const Stroke &stroke, const portals::InputEvent &event) noexcept;
  void set(std::string_view command, KeymapContext context, std::string_view keys);
  void validate() const;

  KeymapProfile profile_{};
  std::chrono::milliseconds timeout_{1000};
  std::vector<Binding> bindings_;
  std::vector<std::pair<std::size_t, std::size_t>> pending_;
  std::size_t strokeIndex_{};
  KeymapContext pendingContext_{};
  std::chrono::steady_clock::time_point deadline_{};
};
} // namespace reader
