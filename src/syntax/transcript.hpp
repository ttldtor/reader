// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace reader::syntax {
/** @param text Private finite lexer/detector copy; the original source is never changed.
 * @return Nothing. NBSP and narrow NBSP become the same number of ASCII-space
 * bytes, preserving every authored UTF-8 byte coordinate, even across spans.
 */
inline void normalizeCodeSpaces(std::string &text) {
  constexpr std::string_view NO_BREAK_SPACE = "\xc2\xa0";
  constexpr std::string_view NARROW_NO_BREAK_SPACE = "\xe2\x80\xaf";

  for (std::size_t offset = 0; offset < text.size();) {
    const auto suffix = std::string_view(text).substr(offset);
    const auto width = suffix.starts_with(NO_BREAK_SPACE)          ? NO_BREAK_SPACE.size()
                       : suffix.starts_with(NARROW_NO_BREAK_SPACE) ? NARROW_NO_BREAK_SPACE.size()
                                                                   : 0;

    if (width == 0) {
      ++offset;

      continue;
    }

    // Normalize only the private lexer/detector copy. Keep its byte offsets
    // identical to the authored UTF-8, including spaces split across spans.
    std::fill_n(text.data() + offset, width, ' ');
    offset += width;
  }
}

enum class PromptKind {
  NONE,
  PYTHON,
  CONTINUATION,
  WINDOWS,
  POWERSHELL,
  SHELL
};

struct Prompt {
  PromptKind kind{PromptKind::NONE};
  std::size_t begin{}, end{}, code{};
  std::size_t calloutBegin{}, calloutEnd{};
  bool incomplete{}; ///< Appending bytes could complete a prompt; ignored for complete-line classification.
};

inline bool promptSpace(char ch) noexcept {
  return ch == ' ' || ch == '\t' || ch == '\r';
}

/** @param bytes Nonempty suffix possibly cut inside one private normalized space.
 * @return Whether completing a split NBSP could still change a prefix decision.
 */
inline bool incompletePromptSpace(std::string_view bytes) noexcept {
  return !bytes.empty() &&
         (std::string_view("\xc2\xa0").starts_with(bytes) || std::string_view("\xe2\x80\xaf").starts_with(bytes));
}

inline std::string_view trimPromptLine(std::string_view line) noexcept {
  while (!line.empty() && promptSpace(line.front())) {
    line.remove_prefix(1);
  }

  while (!line.empty() && promptSpace(line.back())) {
    line.remove_suffix(1);
  }

  return line;
}

inline Prompt linePrompt(std::string_view line) noexcept {
  Prompt result;
  std::size_t begin{};

  while (begin < line.size() && promptSpace(line[begin])) {
    ++begin;
  }

  result.incomplete = begin == line.size();

  auto position = begin;

  while (position < line.size() && line[position] >= '0' && line[position] <= '9') {
    ++position;
  }

  if (position > begin && (position == line.size() || incompletePromptSpace(line.substr(position))))
    result.incomplete = true;

  if (position > begin && position < line.size() && promptSpace(line[position])) {
    const auto afterDigits = position;

    while (position < line.size() && promptSpace(line[position])) {
      ++position;
    }

    const auto candidate = line.substr(position);

    if (candidate.empty() || incompletePromptSpace(candidate) ||
        (candidate.size() < 3 &&
         (std::string_view(">>>").starts_with(candidate) || std::string_view("...").starts_with(candidate))))
      result.incomplete = true;

    if (line.substr(position).starts_with(">>>") || line.substr(position).starts_with("...")) {
      result.calloutBegin = begin;
      result.calloutEnd = afterDigits;
      begin = position;
    }
  }

  const auto text = line.substr(begin);
  const auto python = text.starts_with(">>>");
  const auto continuation = text.starts_with("...");

  if ((text.size() < 3 && (std::string_view(">>>").starts_with(text) || std::string_view("...").starts_with(text))) ||
      ((python || continuation) && incompletePromptSpace(text.substr(3))))
    result.incomplete = true;

  if ((python || continuation) && (text.size() == 3 || promptSpace(text[3]))) {
    result.kind = python ? PromptKind::PYTHON : PromptKind::CONTINUATION;
    result.end = begin + 3;
    result.incomplete = text.size() == 3;
  } else if (text.starts_with("$ ")) {
    result.kind = PromptKind::SHELL;
    result.end = begin + 1;
  } else {
    const bool powershell = text.starts_with("PS ") || text.starts_with("ps ");

    const auto path = powershell ? text.substr(3) : text;

    const bool letter = !path.empty() && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'));

    if (text == "$" || (text.starts_with('$') && incompletePromptSpace(text.substr(1))) ||
        ((text.starts_with("PS") || text.starts_with("ps")) && incompletePromptSpace(text.substr(2))) ||
        (text.size() < 3 && (std::string_view("PS ").starts_with(text) || std::string_view("ps ").starts_with(text))) ||
        (powershell && path.empty()) || (letter && (path.size() == 1 || (path.size() == 2 && path[1] == ':'))))
      result.incomplete = true;

    const bool drive = path.size() >= 3 && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
                       path[1] == ':' && (path[2] == '\\' || path[2] == '/');

    if (drive) {
      const auto end = path.find('>');

      if (end != std::string_view::npos) {
        result.kind = powershell ? PromptKind::POWERSHELL : PromptKind::WINDOWS;
        result.end = begin + (powershell ? 3 : 0) + end + 1;
      } else {
        result.incomplete = true;
      }
    }
  }

  result.begin = begin;
  result.code = result.end;

  if (result.kind != PromptKind::NONE && result.code < line.size() && promptSpace(line[result.code])) {
    ++result.code;
  }

  return result;
}

/** @brief Bounded transcript decision; incomplete prefixes never prove ordinary source. */
struct TranscriptProbe {
  PromptKind kind{PromptKind::NONE}; ///< Existing complete transcript classification.
  bool conclusive{};                 ///< False when missing source bytes could change the decision.
};

/** @param text Original region prefix, already byte-preservingly space-normalized when needed.
 * @param complete Whether this prefix includes the complete logical region.
 * @return Existing first-nonempty/banner/eight-line decision, or explicit incomplete evidence.
 * At most eight source lines are examined; no hidden whole-group scan occurs.
 */
inline TranscriptProbe probeTranscript(std::string_view text, bool complete) noexcept {
  bool banner{};
  unsigned lines{};

  while (!text.empty() && lines++ < 8) {
    const auto end = text.find('\n');
    const auto line = text.substr(0, end);
    const auto trimmed = trimPromptLine(line);
    const bool partial = end == std::string_view::npos && !complete;
    const auto prompt = linePrompt(line);

    if (!trimmed.empty()) {
      if (prompt.kind != PromptKind::NONE && prompt.kind != PromptKind::CONTINUATION) {
        return partial && prompt.incomplete ? TranscriptProbe{} : TranscriptProbe{prompt.kind, true};
      }

      if (!banner && (trimmed.starts_with("Python 2.") || trimmed.starts_with("Python 3."))) {
        banner = true;
      } else if (!banner) {
        const bool bannerPrefix =
          std::string_view("Python 2.").starts_with(trimmed) || std::string_view("Python 3.").starts_with(trimmed);
        const bool splitSpace = incompletePromptSpace(trimmed);

        return {PromptKind::NONE, !(partial && (prompt.incomplete || bannerPrefix || splitSpace))};
      }
    }

    if (end == std::string_view::npos) {
      return {PromptKind::NONE, !partial || (lines >= 8 && !trimmed.empty() && !prompt.incomplete)};
    }

    text.remove_prefix(end + 1);
  }

  return {PromptKind::NONE, complete || lines >= 8};
}

/** @param text Complete finite region or caller-selected heuristic prefix.
 * @return Original complete-input transcript classification; no inference policy is changed.
 */
inline PromptKind transcriptKind(std::string_view text) noexcept {
  return probeTranscript(text, true).kind;
}

/** @param text Bounded source prefix beginning at the logical region start.
 * @param language Canonical selected language, independent of presentation.
 * @return Existing transcript kind only when that language admits its overlay.
 * Diff retains command-prefix overlays; ordinary Python literals are rejected
 * by transcriptKind's first nonempty-line rule before later prompt-like text.
 */
inline PromptKind transcriptKindForLanguage(std::string_view text, std::string_view language) noexcept {
  const auto kind = transcriptKind(text);

  if (language == "python")
    return kind == PromptKind::PYTHON ? kind : PromptKind::NONE;

  const bool console = language == "console" || language == "bash" || language == "batch" || language == "powershell" ||
                       language == "diff";
  const bool command = kind == PromptKind::WINDOWS || kind == PromptKind::POWERSHELL || kind == PromptKind::SHELL;

  return console && command ? kind : PromptKind::NONE;
}

/** @param language Canonical profile with an existing transcript compatibility overlay.
 * @return Whether a bounded source prefix needs transcript eligibility classification.
 */
inline bool transcriptLanguage(std::string_view language) noexcept {
  return language == "python" || language == "console" || language == "bash" || language == "batch" ||
         language == "powershell" || language == "diff";
}

inline bool unifiedDiff(std::string_view text) noexcept {
  auto firstLines = text;

  while (!firstLines.empty()) {
    const auto end = firstLines.find('\n');
    const auto first = trimPromptLine(firstLines.substr(0, end));

    if (!first.empty()) {
      const auto prompt = linePrompt(first);

      const bool command =
        prompt.kind == PromptKind::WINDOWS || prompt.kind == PromptKind::POWERSHELL || prompt.kind == PromptKind::SHELL;

      if (!command && !first.starts_with("--- ") && !first.starts_with("diff ") && !first.starts_with("Index: ")) {
        return false;
      }

      break;
    }

    if (end == std::string_view::npos) {
      break;
    }

    firstLines.remove_prefix(end + 1);
  }

  bool source{}, target{};

  while (!text.empty()) {
    const auto end = text.find('\n');
    const auto line = trimPromptLine(text.substr(0, end));

    if (line.starts_with("--- ")) {
      source = true;
      target = false;
    } else if (source && line.starts_with("+++ ")) {
      target = true;
    } else if (source && target && line.starts_with("@@ ") && line.find(" @@", 3) != std::string_view::npos) {
      return true;
    }

    if (end == std::string_view::npos) {
      break;
    }

    text.remove_prefix(end + 1);
  }

  return false;
}
} // namespace reader::syntax
