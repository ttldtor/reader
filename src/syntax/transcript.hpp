// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include <cstddef>
#include <string_view>

namespace reader::syntax {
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
};

inline bool promptSpace(char ch) noexcept {
  return ch == ' ' || ch == '\t' || ch == '\r';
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

  auto position = begin;

  while (position < line.size() && line[position] >= '0' && line[position] <= '9') {
    ++position;
  }

  if (position > begin && position < line.size() && promptSpace(line[position])) {
    const auto afterDigits = position;

    while (position < line.size() && promptSpace(line[position])) {
      ++position;
    }

    if (line.substr(position).starts_with(">>>") || line.substr(position).starts_with("...")) {
      result.calloutBegin = begin;
      result.calloutEnd = afterDigits;
      begin = position;
    }
  }

  const auto text = line.substr(begin);
  const auto python = text.starts_with(">>>");
  const auto continuation = text.starts_with("...");

  if ((python || continuation) && (text.size() == 3 || promptSpace(text[3]))) {
    result.kind = python ? PromptKind::PYTHON : PromptKind::CONTINUATION;
    result.end = begin + 3;
  } else if (text.starts_with("$ ")) {
    result.kind = PromptKind::SHELL;
    result.end = begin + 1;
  } else {
    const bool powershell = text.starts_with("PS ") || text.starts_with("ps ");

    const auto path = powershell ? text.substr(3) : text;

    const bool drive = path.size() >= 3 && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
                       path[1] == ':' && (path[2] == '\\' || path[2] == '/');

    if (drive) {
      const auto end = path.find('>');

      if (end != std::string_view::npos) {
        result.kind = powershell ? PromptKind::POWERSHELL : PromptKind::WINDOWS;
        result.end = begin + (powershell ? 3 : 0) + end + 1;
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

inline PromptKind transcriptKind(std::string_view text) noexcept {
  bool banner{};
  unsigned lines{};

  while (!text.empty() && lines++ < 8) {
    const auto end = text.find('\n');
    const auto line = text.substr(0, end);
    const auto trimmed = trimPromptLine(line);

    if (!trimmed.empty()) {
      const auto prompt = linePrompt(line);

      if (prompt.kind != PromptKind::NONE && prompt.kind != PromptKind::CONTINUATION) {
        return prompt.kind;
      }

      if (!banner && (trimmed.starts_with("Python 2.") || trimmed.starts_with("Python 3."))) {
        banner = true;
      } else if (!banner) {
        return PromptKind::NONE;
      }
    }

    if (end == std::string_view::npos) {
      break;
    }

    text.remove_prefix(end + 1);
  }

  return PromptKind::NONE;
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
