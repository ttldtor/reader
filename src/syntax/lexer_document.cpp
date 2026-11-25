// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "lexer_document.hpp"
#include <algorithm>
#include <cstring>

namespace reader::syntax {
namespace {
constexpr int UTF8_CODE_PAGE = 65001;
constexpr int BASE_FOLD_LEVEL = 0x400;
constexpr int LEXER_FAILURE = 1;

bool continuation(unsigned char value) noexcept {
  return (value & 0xc0) == 0x80;
}
} // namespace

std::size_t characterWidth(std::string_view text, std::size_t position) noexcept {
  if (position >= text.size()) {
    return 1;
  }

  const auto first = static_cast<unsigned char>(text[position]);
  const std::size_t width = first >= 0xc2 && first <= 0xdf   ? 2
                            : first >= 0xe0 && first <= 0xef ? 3
                            : first >= 0xf0 && first <= 0xf4 ? 4
                                                             : 1;

  if (width > text.size() - position) {
    return 1;
  }

  for (std::size_t index = 1; index < width; ++index) {
    if (!continuation(static_cast<unsigned char>(text[position + index]))) {
      return 1;
    }
  }

  return width;
}

LexerDocument::LexerDocument(std::string_view text) : text_(text), styles_(text.size() + 1), lines_{0} {
  for (std::size_t index = 0; index < text.size(); ++index) {
    if (text[index] == '\n' || (text[index] == '\r' && (index + 1 == text.size() || text[index + 1] != '\n'))) {
      lines_.push_back(static_cast<Sci_Position>(index + 1));
    }
  }

  lineStates_.resize(lines_.size() + 1);
  lineLevels_.resize(lines_.size() + 1, BASE_FOLD_LEVEL);
}

const std::vector<unsigned char> &LexerDocument::styles() const noexcept {
  return styles_;
}

int LexerDocument::errorStatus() const noexcept {
  return error_;
}

int SCI_METHOD LexerDocument::Version() const {
  return Scintilla::dvRelease4;
}

void SCI_METHOD LexerDocument::SetErrorStatus(int status) {
  error_ = status;
}

Sci_Position SCI_METHOD LexerDocument::Length() const {
  return static_cast<Sci_Position>(text_.size());
}

void SCI_METHOD LexerDocument::GetCharRange(char *buffer, Sci_Position position, Sci_Position length) const {
  if (!buffer || length <= 0) {
    return;
  }

  std::memset(buffer, 0, static_cast<std::size_t>(length));

  if (position < 0 || position >= Length()) {
    return;
  }

  const auto available = std::min(length, Length() - position);

  std::memcpy(buffer, text_.data() + position, static_cast<std::size_t>(available));
}

char SCI_METHOD LexerDocument::StyleAt(Sci_Position position) const {
  return position >= 0 && position < static_cast<Sci_Position>(styles_.size())
           ? static_cast<char>(styles_[static_cast<std::size_t>(position)])
           : 0;
}

Sci_Position SCI_METHOD LexerDocument::LineFromPosition(Sci_Position position) const {
  if (position <= 0) {
    return 0;
  }

  const auto found = std::upper_bound(lines_.begin(), lines_.end(), std::min(position, Length()));

  return static_cast<Sci_Position>(found - lines_.begin() - 1);
}

Sci_Position SCI_METHOD LexerDocument::LineStart(Sci_Position line) const {
  if (line < 0) {
    return 0;
  }

  return line < static_cast<Sci_Position>(lines_.size()) ? lines_[static_cast<std::size_t>(line)] : Length();
}

int SCI_METHOD LexerDocument::GetLevel(Sci_Position line) const {
  return line >= 0 && line < static_cast<Sci_Position>(lineLevels_.size()) ? lineLevels_[static_cast<std::size_t>(line)]
                                                                           : BASE_FOLD_LEVEL;
}

int SCI_METHOD LexerDocument::SetLevel(Sci_Position line, int level) {
  const int previous = GetLevel(line);

  if (line >= 0 && line < static_cast<Sci_Position>(lineLevels_.size())) {
    lineLevels_[static_cast<std::size_t>(line)] = level;
  }

  return previous;
}

int SCI_METHOD LexerDocument::GetLineState(Sci_Position line) const {
  return line >= 0 && line < static_cast<Sci_Position>(lineStates_.size()) ? lineStates_[static_cast<std::size_t>(line)]
                                                                           : 0;
}

int SCI_METHOD LexerDocument::SetLineState(Sci_Position line, int state) {
  const int previous = GetLineState(line);

  if (line >= 0 && line < static_cast<Sci_Position>(lineStates_.size())) {
    lineStates_[static_cast<std::size_t>(line)] = state;
  }

  return previous;
}

void SCI_METHOD LexerDocument::StartStyling(Sci_Position position) {
  styled_ = position;
}

bool LexerDocument::validStyleRange(Sci_Position length) const noexcept {
  return length >= 0 && styled_ >= 0 && styled_ <= Length() && length <= Length() - styled_;
}

bool SCI_METHOD LexerDocument::SetStyleFor(Sci_Position length, char style) {
  if (!validStyleRange(length)) {
    error_ = LEXER_FAILURE;

    return false;
  }

  std::fill_n(styles_.begin() + styled_, length, static_cast<unsigned char>(style));
  styled_ += length;

  return true;
}

bool SCI_METHOD LexerDocument::SetStyles(Sci_Position length, const char *styles) {
  if (!validStyleRange(length) || (!styles && length != 0)) {
    error_ = LEXER_FAILURE;

    return false;
  }

  if (length != 0) {
    std::memcpy(styles_.data() + styled_, styles, static_cast<std::size_t>(length));
  }

  styled_ += length;

  return true;
}

void SCI_METHOD LexerDocument::DecorationSetCurrentIndicator(int) {
}

void SCI_METHOD LexerDocument::DecorationFillRange(Sci_Position, int, Sci_Position) {
}

void SCI_METHOD LexerDocument::ChangeLexerState(Sci_Position, Sci_Position) {
}

int SCI_METHOD LexerDocument::CodePage() const {
  return UTF8_CODE_PAGE;
}

bool SCI_METHOD LexerDocument::IsDBCSLeadByte(char) const {
  return false;
}

const char *SCI_METHOD LexerDocument::BufferPointer() {
  return text_.data();
}

int SCI_METHOD LexerDocument::GetLineIndentation(Sci_Position line) {
  int columns = 0;

  for (auto position = LineStart(line); position < LineEnd(line); ++position) {
    if (text_[static_cast<std::size_t>(position)] == ' ') {
      ++columns;
    } else if (text_[static_cast<std::size_t>(position)] == '\t') {
      constexpr int TAB_COLUMNS = 4;

      columns += TAB_COLUMNS - columns % TAB_COLUMNS;
    } else {
      break;
    }
  }

  return columns;
}

Sci_Position SCI_METHOD LexerDocument::LineEnd(Sci_Position line) const {
  if (line < 0) {
    return 0;
  }

  auto end = LineStart(line + 1);
  const auto start = LineStart(line);

  if (end > start && text_[static_cast<std::size_t>(end - 1)] == '\n') {
    --end;
  }

  if (end > start && text_[static_cast<std::size_t>(end - 1)] == '\r') {
    --end;
  }

  return end;
}

Sci_Position SCI_METHOD LexerDocument::GetRelativePosition(Sci_Position position, Sci_Position offset) const {
  if (position < 0 || position > Length()) {
    return -1;
  }

  while (offset < 0) {
    if (position == 0) {
      return -1;
    }

    --position;

    while (position > 0 && continuation(static_cast<unsigned char>(text_[static_cast<std::size_t>(position)]))) {
      --position;
    }

    ++offset;
  }

  while (offset > 0) {
    if (position >= Length()) {
      return -1;
    }

    position += static_cast<Sci_Position>(characterWidth(text_, static_cast<std::size_t>(position)));
    --offset;
  }

  return position;
}

int SCI_METHOD LexerDocument::GetCharacterAndWidth(Sci_Position position, Sci_Position *width) const {
  if (position < 0 || position >= Length()) {
    if (width) {
      *width = 1;
    }

    return 0;
  }

  const auto count = characterWidth(text_, static_cast<std::size_t>(position));
  const auto first = static_cast<unsigned char>(text_[static_cast<std::size_t>(position)]);

  int value = count == 1 ? first : first & (0x7f >> count);

  for (std::size_t index = 1; index < count; ++index) {
    value = (value << 6) | (static_cast<unsigned char>(text_[static_cast<std::size_t>(position) + index]) & 0x3f);
  }

  if (width) {
    *width = static_cast<Sci_Position>(count);
  }

  return value;
}
} // namespace reader::syntax
