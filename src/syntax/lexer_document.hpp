// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "ILexer.h"
#include <string_view>
#include <vector>

namespace reader::syntax {
// Synchronous byte/style bridge. The caller owns text for the entire Lex call.
class LexerDocument final : public Scintilla::IDocument {
public:
  explicit LexerDocument(std::string_view text);
  const std::vector<unsigned char> &styles() const noexcept;
  int errorStatus() const noexcept;
  int SCI_METHOD Version() const override;
  void SCI_METHOD SetErrorStatus(int status) override;
  Sci_Position SCI_METHOD Length() const override;
  void SCI_METHOD GetCharRange(char *buffer, Sci_Position position, Sci_Position length) const override;
  char SCI_METHOD StyleAt(Sci_Position position) const override;
  Sci_Position SCI_METHOD LineFromPosition(Sci_Position position) const override;
  Sci_Position SCI_METHOD LineStart(Sci_Position line) const override;
  int SCI_METHOD GetLevel(Sci_Position line) const override;
  int SCI_METHOD SetLevel(Sci_Position line, int level) override;
  int SCI_METHOD GetLineState(Sci_Position line) const override;
  int SCI_METHOD SetLineState(Sci_Position line, int state) override;
  void SCI_METHOD StartStyling(Sci_Position position) override;
  bool SCI_METHOD SetStyleFor(Sci_Position length, char style) override;
  bool SCI_METHOD SetStyles(Sci_Position length, const char *styles) override;
  void SCI_METHOD DecorationSetCurrentIndicator(int indicator) override;
  void SCI_METHOD DecorationFillRange(Sci_Position position, int value, Sci_Position length) override;
  void SCI_METHOD ChangeLexerState(Sci_Position start, Sci_Position end) override;
  int SCI_METHOD CodePage() const override;
  bool SCI_METHOD IsDBCSLeadByte(char ch) const override;
  const char *SCI_METHOD BufferPointer() override;
  int SCI_METHOD GetLineIndentation(Sci_Position line) override;
  Sci_Position SCI_METHOD LineEnd(Sci_Position line) const override;
  Sci_Position SCI_METHOD GetRelativePosition(Sci_Position position, Sci_Position offset) const override;
  int SCI_METHOD GetCharacterAndWidth(Sci_Position position, Sci_Position *width) const override;

private:
  bool validStyleRange(Sci_Position length) const noexcept;
  std::string_view text_;
  std::vector<unsigned char> styles_;
  std::vector<Sci_Position> lines_;
  std::vector<int> lineStates_;
  std::vector<int> lineLevels_;
  Sci_Position styled_{};
  int error_{};
};

std::size_t characterWidth(std::string_view text, std::size_t position) noexcept;
} // namespace reader::syntax
