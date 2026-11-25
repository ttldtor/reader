#include "lexer_document.hpp"
#include "reader/syntax.hpp"
#include "registry.hpp"
#include "transcript.hpp"
#include <ILexer.h>

#include <Lexilla.h>
#include <SciLexer.h>

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace reader {
namespace {
using syntax::LanguageRecord;
using syntax::Selection;
constexpr int LEXER_OUT_OF_MEMORY = 2;
constexpr std::size_t STYLE_COUNT = 256;
constexpr std::size_t MAX_HEADING_BYTES = 512;
constexpr std::size_t MAX_CAPTION_BYTES = 160;
constexpr std::size_t MAX_TITLE_BYTES = 512;

struct ReleaseLexer {
  void operator()(Scintilla::ILexer5 *lexer) const {
    if (lexer) {
      lexer->Release();
    }
  }
};

using Lexer = std::unique_ptr<Scintilla::ILexer5, ReleaseLexer>;

bool sameStyle(const Span &left, const Span &right, CodeToken effectiveRole) {
  return left.bold == right.bold && left.italic == right.italic && left.underline == right.underline &&
         left.link == right.link && left.code == right.code && left.authoredToken == right.authoredToken &&
         left.token == effectiveRole;
}

std::string paragraphText(const Paragraph &paragraph, std::size_t cap) {
  std::string text;

  for (const auto &span : paragraph.spans) {
    text.append(span.text, 0, std::min(span.text.size(), cap - text.size()));

    if (text.size() == cap) {
      break;
    }
  }

  return text;
}

void resetAnnotations(Document &document, SyntaxMode mode) {
  for (auto &block : document.blocks) {
    if (auto *paragraph = std::get_if<Paragraph>(&block)) {
      paragraph->syntaxLanguage.clear();
      paragraph->languageSource = CodeLanguageSource::NONE;

      for (auto &span : paragraph->spans) {
        span.token = mode == SyntaxMode::OFF ? CodeToken::NONE : span.authoredToken;
      }
    }
  }
}

void normalizeCodeSpaces(std::string &text) {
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

CodeToken legacyLispToken(int style) noexcept {
  // The pinned legacy Lisp module has numeric styles but no named-style metadata.
  switch (style) {
  case SCE_LISP_COMMENT:
  case SCE_LISP_MULTI_COMMENT:
    return CodeToken::COMMENT;
  case SCE_LISP_NUMBER:
    return CodeToken::NUMBER;
  case SCE_LISP_KEYWORD:
  case SCE_LISP_KEYWORD_KW:
    return CodeToken::KEYWORD;
  case SCE_LISP_STRING:
    return CodeToken::STRING;
  case SCE_LISP_STRINGEOL:
    return CodeToken::ERROR;
  case SCE_LISP_OPERATOR:
    return CodeToken::OPERATOR;
  case SCE_LISP_SYMBOL:
  case SCE_LISP_SPECIAL:
    return CodeToken::VARIABLE;
  default:
    return CodeToken::TEXT;
  }
}

CodeToken diffToken(int style) noexcept {
  switch (style) {
  case SCE_DIFF_ADDED:
  case SCE_DIFF_PATCH_ADD:
    return CodeToken::DIFF_ADDED;
  case SCE_DIFF_DELETED:
  case SCE_DIFF_PATCH_DELETE:
  case SCE_DIFF_REMOVED_PATCH_ADD:
  case SCE_DIFF_REMOVED_PATCH_DELETE:
    return CodeToken::DIFF_REMOVED;
  case SCE_DIFF_HEADER:
  case SCE_DIFF_POSITION:
  case SCE_DIFF_COMMAND:
  case SCE_DIFF_CHANGED:
    return CodeToken::DIFF_HEADER;
  case SCE_DIFF_COMMENT:
    return CodeToken::COMMENT;
  default:
    return CodeToken::TEXT;
  }
}

void maskLexerBytes(std::string &text, std::size_t begin, std::size_t end) {
  for (auto index = begin; index < end; ++index) {
    if (text[index] != '\r' && text[index] != '\n') {
      text[index] = ' ';
    }
  }
}

std::vector<CodeToken> prepareTranscript(std::string_view text, const LanguageRecord &language,
                                         std::string &lexerText) {
  using syntax::PromptKind;

  const auto kind = syntax::transcriptKind(text);
  const bool python = language.name == "python" && kind == PromptKind::PYTHON;
  const bool console =
    (language.name == "console" || language.name == "bash" || language.name == "batch" ||
     language.name == "powershell") &&
    (kind == PromptKind::WINDOWS || kind == PromptKind::POWERSHELL || kind == PromptKind::SHELL);
  const bool diff = language.name == "diff";

  if (!python && !console && !diff) {
    return {};
  }

  std::vector<CodeToken> overlay(text.size(), CodeToken::NONE);

  const auto mark = [&](std::size_t begin, std::size_t end, CodeToken role) {
    std::fill(overlay.begin() + static_cast<std::ptrdiff_t>(begin),
              overlay.begin() + static_cast<std::ptrdiff_t>(end), role);
  };

  for (std::size_t offset = 0; offset < text.size();) {
    const auto newline = text.find('\n', offset);
    const auto end = newline == std::string_view::npos ? text.size() : newline;
    const auto line = text.substr(offset, end - offset);
    const auto prompt = syntax::linePrompt(line);
    const bool input = python ? prompt.kind == PromptKind::PYTHON || prompt.kind == PromptKind::CONTINUATION
                       : console
                         ? prompt.kind == kind
                         : prompt.kind == PromptKind::WINDOWS || prompt.kind == PromptKind::POWERSHELL ||
                             prompt.kind == PromptKind::SHELL;

    if (input) {
      maskLexerBytes(lexerText, offset, offset + prompt.code);
      mark(offset + prompt.begin, offset + prompt.end, CodeToken::PROMPT);

      if (prompt.calloutEnd != prompt.calloutBegin) {
        mark(offset + prompt.calloutBegin, offset + prompt.calloutEnd, CodeToken::NUMBER);
      }

      if (!python) {
        auto commandEnd = prompt.code;

        while (commandEnd < line.size() && !syntax::promptSpace(line[commandEnd]) &&
               line[commandEnd] != ';' && line[commandEnd] != '|' && line[commandEnd] != '&') {
          ++commandEnd;
        }

        mark(offset + prompt.code, offset + commandEnd, CodeToken::FUNCTION);
      }
    } else if (!diff) {
      maskLexerBytes(lexerText, offset, end);
      mark(offset, end, CodeToken::OUTPUT);
    }

    if (newline == std::string_view::npos) {
      break;
    }

    offset = newline + 1;
  }

  return overlay;
}

std::vector<CodeToken> lexicalTokens(std::string_view text, const LanguageRecord &language) {
  std::vector<CodeToken> tokens(text.size(), CodeToken::TEXT);

  if (language.lexer == "null" || text.empty()) {
    return tokens;
  }

  // Lexilla's global catalogue is populated lazily. Complete that mutation once
  // before independent lexer instances are used by synchronous loading calls.
  static std::once_flag CATALOGUE_READY;

  std::call_once(CATALOGUE_READY, [] { (void)GetLexerCount(); });

  const std::string lexerName(language.lexer);
  Lexer lexer(CreateLexer(lexerName.c_str()));

  if (!lexer) {
    return tokens;
  }

  for (std::size_t index = 0; index < language.keywords.size(); ++index) {
    lexer->WordListSet(static_cast<int>(index), language.keywords[index]);
  }

  // Inactive-code preprocessing needs project definitions, which book examples
  // do not supply. Keep every authored branch visible in its normal token style.
  lexer->PropertySet("lexer.cpp.track.preprocessor", "0");

  if (language.name == "javascript" || language.name == "typescript") {
    lexer->PropertySet("lexer.cpp.allow.dollars", "1");
    lexer->PropertySet("lexer.cpp.backquoted.strings", "1");
    lexer->PropertySet("lexer.cpp.escape.sequence", "1");
  }

  if (language.name == "kotlin" || language.name == "scala") {
    lexer->PropertySet("lexer.cpp.triplequoted.strings", "1");
  }

  // Some upstream lexers (notably Caml) treat EOF NUL as an operator
  // terminator and advance past EOF without a final line separator. Provide
  // a private terminal LF and retain styles only for the original byte prefix.
  std::string lexerText(text);
  const auto overlay = prepareTranscript(text, language, lexerText);

  if (lexerText.back() != '\n' && lexerText.back() != '\r') {
    lexerText += '\n';
  }

  syntax::LexerDocument bridge(lexerText);

  lexer->Lex(0, static_cast<Sci_Position>(lexerText.size()), 0, &bridge);

  if (bridge.errorStatus() == LEXER_OUT_OF_MEMORY) {
    throw std::bad_alloc{};
  }

  if (bridge.errorStatus() != 0) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Syntax lexer failed to classify the bounded code region");
  }

  std::array<CodeToken, STYLE_COUNT> roles;

  roles.fill(CodeToken::TEXT);

  for (std::size_t index = 0; index < roles.size(); ++index) {
    const auto *tags = lexer->TagsOfStyle(static_cast<int>(index));
    const auto *name = lexer->NameOfStyle(static_cast<int>(index));

    const bool legacyLisp = language.lexer == "lisp" && (!tags || !*tags) && (!name || !*name);

    roles[index] = language.lexer == "diff" ? diffToken(static_cast<int>(index))
                   : legacyLisp             ? legacyLispToken(static_cast<int>(index))
                                            : syntax::semanticToken(tags ? tags : "", name ? name : "");
  }

  const auto &styles = bridge.styles();

  for (std::size_t index = 0; index < text.size();) {
    const auto width = syntax::characterWidth(text, index);
    const auto role =
      !overlay.empty() && overlay[index] != CodeToken::NONE ? overlay[index] : roles[styles[index]];

    std::fill_n(tokens.begin() + static_cast<std::ptrdiff_t>(index), width, role);
    index += width;
  }

  return tokens;
}

struct Region {
  std::size_t first{}, end{};
  std::string text;
  std::vector<std::size_t> paragraphStarts;
  std::string_view authorLanguage;
  bool candidate{true};
  bool oversized{};
};

Region collectRegion(const Document &document, std::size_t first, const SyntaxOptions &options) {
  Region region;

  region.first = first;
  region.end = first;

  const auto &initial = std::get<Paragraph>(document.blocks[first]);
  const auto group = initial.codeGroup;

  while (region.end < document.blocks.size()) {
    const auto *paragraph = std::get_if<Paragraph>(&document.blocks[region.end]);

    if (!paragraph || (region.end != first && (group == 0 || paragraph->codeGroup != group))) {
      break;
    }

    region.candidate = region.candidate && paragraph->codeCandidate;

    if (region.authorLanguage.empty() && !paragraph->codeLanguage.empty()) {
      region.authorLanguage = paragraph->codeLanguage;
    }

    if (region.end != first && !region.oversized) {
      if (region.text.size() == options.maxBlockBytes) {
        region.oversized = true;
      } else {
        region.text += '\n';
      }
    }

    region.paragraphStarts.push_back(region.text.size());

    for (const auto &span : paragraph->spans) {
      if (region.oversized) {
        continue;
      }

      if (span.text.size() > options.maxBlockBytes - region.text.size()) {
        region.oversized = true;
        continue;
      }

      region.text += span.text;
    }

    ++region.end;
  }

  return region;
}

Selection selectLanguage(const Region &region, std::string_view heading, const SyntaxOptions &options,
                         const LanguageRecord *bookContext) {
  if (!region.authorLanguage.empty()) {
    const auto *language = syntax::findLanguage(region.authorLanguage);

    return {language ? language : syntax::findLanguage("plain"), CodeLanguageSource::AUTHOR, true};
  }

  if (!options.language.empty()) {
    return {syntax::findLanguage(options.language), CodeLanguageSource::OVERRIDE, true};
  }

  if (options.mode == SyntaxMode::AUTHOR) {
    return {};
  }

  return syntax::detectLanguage(region.text.substr(0, options.maxProbeBytes), heading, region.candidate,
                                bookContext);
}

struct StyledParagraph {
  std::size_t index;
  std::vector<Span> spans;
};

bool stageRegion(const Document &document, const Region &region, const std::vector<CodeToken> &tokens,
                 std::size_t availableRuns, std::size_t availableBytes, std::vector<StyledParagraph> &staged,
                 std::size_t &usedRuns, std::size_t &usedBytes) {
  usedRuns = 0;
  usedBytes = 0;

  for (auto index = region.first; index < region.end; ++index) {
    const auto &paragraph = std::get<Paragraph>(document.blocks[index]);
    auto position = region.paragraphStarts[index - region.first];
    StyledParagraph next{index, {}};
    const auto append = [&](const Span &source, std::string_view slice, CodeToken role) {
      const bool merge = !next.spans.empty() && sameStyle(next.spans.back(), source, role);
      if (slice.size() > availableBytes - usedBytes) {
        return false;
      }

      auto charge = slice.size();

      if (!merge) {
        const auto metadataRoom = availableBytes - usedBytes - charge;

        if (usedRuns == availableRuns || sizeof(Span) > metadataRoom ||
            source.link.size() > metadataRoom - sizeof(Span)) {
          return false;
        }

        charge += sizeof(Span) + source.link.size();
      }

      // Check both budgets before copying an owning URI into another run.
      // This bounds metadata amplification as well as dense source token runs.
      if (merge) {
        next.spans.back().text.append(slice);
      } else {
        next.spans.push_back({std::string(slice), source.bold, source.italic, source.underline, source.link,
                              source.code, source.authoredToken, role});
        ++usedRuns;
      }

      usedBytes += charge;

      return true;
    };

    for (const auto &original : paragraph.spans) {
      if (original.text.empty()) {
        if (!append(original, {}, original.token)) {
          return false;
        }

        continue;
      }

      std::size_t start{};

      while (start < original.text.size()) {
        const auto role =
          original.authoredToken != CodeToken::NONE ? original.authoredToken : tokens[position + start];
        auto end = start;

        do {
          end += syntax::characterWidth(original.text, end);
        } while (end < original.text.size() &&
                 (original.authoredToken != CodeToken::NONE ? original.authoredToken
                                                            : tokens[position + end]) == role);

        if (!append(original, std::string_view(original.text).substr(start, end - start), role)) {
          return false;
        }

        start = end;
      }

      position += original.text.size();
    }

    staged.push_back(std::move(next));
  }

  return true;
}

void publishRegion(Document &document, const Selection &selection, std::vector<StyledParagraph> staged) {
  // Region staging enforces the global run budget before any source spans are
  // replaced. Failure to fit therefore retains every paragraph's author view.
  for (auto &item : staged) {
    auto &paragraph = std::get<Paragraph>(document.blocks[item.index]);

    paragraph.syntaxLanguage = selection.language->name;
    paragraph.languageSource = selection.source;
    paragraph.spans = std::move(item.spans);
  }
}

} // namespace

void highlightCode(Document &document, const SyntaxOptions &options) {
  if (options.maxBlockBytes == 0 || options.maxProbeBytes == 0 || options.maxTokenRuns == 0 ||
      options.maxAnnotationBytes == 0 ||
      options.maxBlockBytes >= static_cast<std::size_t>(std::numeric_limits<Sci_Position>::max()) ||
      (options.mode != SyntaxMode::AUTO && options.mode != SyntaxMode::AUTHOR &&
       options.mode != SyntaxMode::OFF) ||
      (!options.language.empty() && !syntax::findLanguage(options.language))) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid code-highlighting options");
  }

  resetAnnotations(document, options.mode);

  if (options.mode == SyntaxMode::OFF) {
    return;
  }

  std::string heading;
  const auto bookContext = syntax::bookLanguage(std::string_view(document.title).substr(0, MAX_TITLE_BYTES));
  auto remainingRuns = options.maxTokenRuns;
  auto remainingBytes = options.maxAnnotationBytes;

  for (std::size_t index = 0; index < document.blocks.size();) {
    const auto *paragraph = std::get_if<Paragraph>(&document.blocks[index]);

    if (!paragraph) {
      ++index;
      continue;
    }

    if (paragraph->heading != 0) {
      heading = paragraphText(*paragraph, MAX_HEADING_BYTES);
    }

    if (paragraph->codeGroup == 0 && !paragraph->preformatted) {
      const auto caption = paragraphText(*paragraph, MAX_CAPTION_BYTES + 1);

      if (caption.size() <= MAX_CAPTION_BYTES && syntax::isCodeCaption(caption)) {
        heading = caption;
      }

      ++index;
      continue;
    }

    auto region = collectRegion(document, index, options);

    index = region.end;

    if (region.oversized) {
      continue;
    }

    if ((remainingRuns == 0 || remainingBytes == 0) && options.mode == SyntaxMode::AUTO) {
      continue;
    }

    normalizeCodeSpaces(region.text);

    const auto selection = selectLanguage(region, heading, options, bookContext);

    if (!selection.language) {
      continue;
    }

    if (options.mode == SyntaxMode::AUTHOR) {
      for (auto block = region.first; block < region.end; ++block) {
        auto &item = std::get<Paragraph>(document.blocks[block]);

        item.syntaxLanguage = selection.language->name;
        item.languageSource = selection.source;
      }

      continue;
    }

    const auto tokens = lexicalTokens(region.text, *selection.language);

    std::vector<StyledParagraph> staged;
    std::size_t usedRuns{}, usedBytes{};

    if (!stageRegion(document, region, tokens, remainingRuns, remainingBytes, staged, usedRuns, usedBytes)) {
      remainingRuns = 0;
      remainingBytes = 0;
      continue;
    }

    remainingRuns -= usedRuns;
    remainingBytes -= usedBytes;
    publishRegion(document, selection, std::move(staged));
  }
}
} // namespace reader
