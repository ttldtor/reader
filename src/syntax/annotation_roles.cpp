// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/syntax_annotations.hpp"
#include <array>

namespace reader {
namespace {
using Role = portals::SemanticRole;
constexpr std::array<CodeAnnotationRole, 20> ROLES{{
  {{}, {}},
  {"syntax.normal", Role::NORMAL},
  {"syntax.keyword", Role::KEYWORD},
  {"syntax.type", Role::IDENTIFIER},
  {"syntax.function", Role::IDENTIFIER},
  {"syntax.variable", Role::IDENTIFIER},
  {"syntax.string", Role::STRING},
  {"syntax.number", Role::NUMBER},
  {"syntax.comment", Role::COMMENT},
  {"syntax.operator", Role::OPERATOR},
  {"syntax.punctuation", Role::OPERATOR},
  {"syntax.preprocessor", Role::MARKUP},
  {"syntax.tag", Role::MARKUP},
  {"syntax.attribute", Role::IDENTIFIER},
  {"reader.prompt", Role::NORMAL},
  {"reader.output", Role::NORMAL},
  {"reader.error", Role::NORMAL},
  {"reader.diff-added", Role::NORMAL},
  {"reader.diff-removed", Role::NORMAL},
  {"reader.diff-header", Role::MARKUP},
}};
static_assert(static_cast<std::size_t>(CodeToken::DIFF_HEADER) + 1 == ROLES.size());
} // namespace

CodeAnnotationRole codeAnnotationRole(CodeToken token) noexcept {
  const auto index = static_cast<std::size_t>(token);
  return index < ROLES.size() ? ROLES[index] : CodeAnnotationRole{};
}

CodeToken codeAnnotationToken(std::string_view key) noexcept {
  if (key == "syntax.error") return CodeToken::ERROR;
  if (key == "syntax.diff-added") return CodeToken::DIFF_ADDED;
  if (key == "syntax.diff-removed") return CodeToken::DIFF_REMOVED;
  if (key == "syntax.diff-header") return CodeToken::DIFF_HEADER;
  for (std::size_t index = 1; index < ROLES.size(); ++index) {
    if (ROLES[index].key == key) {
      return static_cast<CodeToken>(index);
    }
  }
  return CodeToken::NONE;
}
} // namespace reader
