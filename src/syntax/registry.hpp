// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "reader/syntax.hpp"
#include <array>

namespace reader::syntax {
struct LanguageRecord {
  std::string_view name;
  std::string_view lexer;
  std::array<const char *, 9> keywords;
};

struct Selection {
  const LanguageRecord *language{};
  CodeLanguageSource source{CodeLanguageSource::NONE};
  bool strong{};
};

const LanguageRecord *findLanguage(std::string_view name) noexcept;
bool isCodeCaption(std::string_view text) noexcept;
const LanguageRecord *bookLanguage(std::string_view title) noexcept;
Selection detectLanguage(std::string_view text, std::string_view heading, bool candidate,
                         const LanguageRecord *bookContext = nullptr);
CodeToken semanticToken(std::string_view tags, std::string_view name) noexcept;
} // namespace reader::syntax
