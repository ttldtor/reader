// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "lexer_document.hpp"
#include "reader/syntax.hpp"
#include "reader/syntax_annotations.hpp"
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
#include <portals/text_annotations.hpp>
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

CodeToken legacyJsonToken(int style) noexcept {
  // The pinned legacy JSON module exposes numeric styles without named-style metadata.
  switch (style) {
  case SCE_JSON_DEFAULT:
    return CodeToken::TEXT;
  case SCE_JSON_NUMBER:
    return CodeToken::NUMBER;
  case SCE_JSON_STRING:
  case SCE_JSON_ESCAPESEQUENCE:
  case SCE_JSON_URI:
  case SCE_JSON_COMPACTIRI:
    return CodeToken::STRING;
  case SCE_JSON_PROPERTYNAME:
    return CodeToken::ATTRIBUTE;
  case SCE_JSON_LINECOMMENT:
  case SCE_JSON_BLOCKCOMMENT:
    return CodeToken::COMMENT;
  case SCE_JSON_OPERATOR:
    return CodeToken::OPERATOR;
  case SCE_JSON_KEYWORD:
  case SCE_JSON_LDKEYWORD:
    return CodeToken::KEYWORD;
  case SCE_JSON_STRINGEOL:
  case SCE_JSON_ERROR:
    return CodeToken::ERROR;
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
  const bool console = (language.name == "console" || language.name == "bash" || language.name == "batch" ||
                        language.name == "powershell") &&
                       (kind == PromptKind::WINDOWS || kind == PromptKind::POWERSHELL || kind == PromptKind::SHELL);
  const bool diff = language.name == "diff";

  if (!python && !console && !diff) {
    return {};
  }

  std::vector<CodeToken> overlay(text.size(), CodeToken::NONE);

  const auto mark = [&](std::size_t begin, std::size_t end, CodeToken role) {
    std::fill(overlay.begin() + static_cast<std::ptrdiff_t>(begin), overlay.begin() + static_cast<std::ptrdiff_t>(end),
              role);
  };

  for (std::size_t offset = 0; offset < text.size();) {
    const auto newline = text.find('\n', offset);
    const auto end = newline == std::string_view::npos ? text.size() : newline;
    const auto line = text.substr(offset, end - offset);
    const auto prompt = syntax::linePrompt(line);

    const bool input = python    ? prompt.kind == PromptKind::PYTHON || prompt.kind == PromptKind::CONTINUATION
                       : console ? prompt.kind == kind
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

        while (commandEnd < line.size() && !syntax::promptSpace(line[commandEnd]) && line[commandEnd] != ';' &&
               line[commandEnd] != '|' && line[commandEnd] != '&') {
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

bool lexicalTokens(std::string_view text, const LanguageRecord &language, std::vector<CodeToken> &tokens) {
  tokens.assign(text.size(), CodeToken::TEXT);

  if (language.lexer == "null" || text.empty()) {
    return true;
  }

  // Lexilla's global catalogue is populated lazily. Complete that mutation once
  // before independent lexer instances are used by synchronous loading calls.
  static std::once_flag CATALOGUE_READY;

  std::call_once(CATALOGUE_READY, [] {
    (void)GetLexerCount();
  });

  const std::string lexerName(language.lexer);
  Lexer lexer(CreateLexer(lexerName.c_str()));

  if (!lexer) {
    return false;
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

  if (language.name == "kotlin") {
    lexer->PropertySet("lexer.cpp.digit.separator", "_");
  }

  // Some upstream lexers (notably Caml) treat EOF NUL as an operator
  // terminator and advance past EOF without a final line separator. Provide
  // a private terminal LF and retain styles only for the original byte prefix.
  std::string lexerText(text);
  normalizeCodeSpaces(lexerText);
  const auto overlay = prepareTranscript(lexerText, language, lexerText);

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
    const bool legacyJson = language.lexer == "json" && (!tags || !*tags) && (!name || !*name);

    roles[index] = language.lexer == "diff" ? diffToken(static_cast<int>(index))
                   : legacyLisp             ? legacyLispToken(static_cast<int>(index))
                   : legacyJson             ? legacyJsonToken(static_cast<int>(index))
                                            : syntax::semanticToken(tags ? tags : "", name ? name : "");
  }

  const auto &styles = bridge.styles();

  for (std::size_t index = 0; index < text.size();) {
    const auto width = syntax::characterWidth(text, index);
    const auto role = !overlay.empty() && overlay[index] != CodeToken::NONE ? overlay[index] : roles[styles[index]];

    std::fill_n(tokens.begin() + static_cast<std::ptrdiff_t>(index), width, role);
    index += width;
  }

  return true;
}

struct Region {
  std::size_t first{}, end{};
  std::string text;
  std::vector<std::size_t> paragraphStarts;
  std::string_view authorLanguage;
  CodeLanguageSource languageHintSource{CodeLanguageSource::AUTHOR};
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
      region.languageHintSource = paragraph->codeLanguageHintSource;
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
    const bool filenameHint = region.languageHintSource == CodeLanguageSource::FILENAME;

    if (filenameHint && !options.language.empty()) {
      return {syntax::findLanguage(options.language), CodeLanguageSource::OVERRIDE, true};
    }

    const auto *language = syntax::findLanguage(region.authorLanguage);

    return {language ? language : syntax::findLanguage("plain"),
            filenameHint ? CodeLanguageSource::FILENAME : CodeLanguageSource::AUTHOR, true};
  }

  if (!options.language.empty()) {
    return {syntax::findLanguage(options.language), CodeLanguageSource::OVERRIDE, true};
  }

  if (options.mode == SyntaxMode::AUTHOR) {
    return {};
  }

  auto probe = region.text.substr(0, options.maxProbeBytes);
  normalizeCodeSpaces(probe);
  return syntax::detectLanguage(probe, heading, region.candidate, bookContext);
}

struct StyledParagraph {
  std::size_t index;
  std::vector<Span> spans;
};

bool checkedRegionMapping(const Document &document, const Region &region,
                          const portals::TextAnnotationSnapshot &snapshot) {
  if (snapshot.text() != region.text || region.paragraphStarts.size() != region.end - region.first) {
    return false;
  }
  for (auto index = region.first; index < region.end; ++index) {
    auto position = region.paragraphStarts[index - region.first];
    if (!snapshot.scalarBoundary(position)) {
      return false;
    }
    for (const auto &span : std::get<Paragraph>(document.blocks[index]).spans) {
      if (position > region.text.size() || span.text.size() > region.text.size() - position ||
          std::string_view(region.text).substr(position, span.text.size()) != span.text) {
        return false;
      }
      position += span.text.size();
    }
    // Authored spans may divide one scalar. They remain byte fragments; common runs do not split it.
    if (!snapshot.scalarBoundary(position)) {
      return false;
    }
  }
  return true;
}

bool stageRegion(const Document &document, const Region &region, const portals::TextAnnotations &annotations,
                 std::size_t availableRuns, std::size_t availableBytes, std::vector<StyledParagraph> &staged,
                 std::size_t &usedRuns, std::size_t &usedBytes) {
  usedRuns = 0;
  usedBytes = 0;
  const auto runs = annotations.runs();
  const auto roles = annotations.roles();
  std::size_t nextRun{};
  const auto roleAt = [&](std::size_t offset) {
    while (nextRun < runs.size() && runs[nextRun].byteOffset + runs[nextRun].byteLength <= offset) {
      ++nextRun;
    }
    return nextRun < runs.size() && runs[nextRun].byteOffset <= offset
             ? codeAnnotationToken(roles[runs[nextRun].role].key)
             : CodeToken::NONE;
  };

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
        const auto role = original.authoredToken != CodeToken::NONE ? original.authoredToken : roleAt(position + start);
        auto end = start;

        do {
          end += syntax::characterWidth(original.text, end);
        } while (end < original.text.size() &&
                 (original.authoredToken != CodeToken::NONE ? original.authoredToken : roleAt(position + end)) == role);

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

std::expected<std::shared_ptr<const portals::TextAnnotationSnapshot>, portals::SourceError>
annotationSnapshot(std::string_view text, const LanguageRecord &language, const CodeAnnotationContext &context,
                   const std::shared_ptr<portals::SourceBudget> &budget, const CodeAnnotationOptions &options) {
  portals::TextAnnotationKey key;
  key.resource = context.resource;
  key.session = context.session;
  key.revision = context.revision;
  key.region = std::to_string(context.region);
  key.sourceLength = text.size();
  key.representation = "reader.logical-code-region.utf8";
  key.language = language.name;
  key.options = "reader-region-v1;nbsp=byte-preserving;transcript=overlay;cpp-preprocessor=off";
  key.backend = "reader.lexilla";
  key.backendVersion = READER_LEXILLA_REVISION;

  portals::TextAnnotationLimits limits;
  limits.maxSnapshotBytes = options.maxSourceBytes;
  limits.maxRoles = static_cast<std::size_t>(CodeToken::DIFF_HEADER);
  limits.maxRoleBytes = 512;
  limits.maxRuns = std::min(options.maxRuns, std::max(std::size_t{1}, text.size()));
  limits.maxResultBytes = options.maxResultBytes;
  return portals::TextAnnotationSnapshot::create(key, text, budget, limits);
}

std::expected<portals::SourceCredit, portals::SourceError>
reserveLexicalBridge(const std::shared_ptr<portals::SourceBudget> &budget, std::size_t sourceBytes,
                     std::size_t maxBytes) {
  // Admission covers this adapter's bounded bridge buffers, not all upstream allocator calls or RSS.
  constexpr std::size_t BYTES_PER_SOURCE_BYTE = 64;
  constexpr std::size_t METADATA_BYTES = 64 * 1024;
  if (sourceBytes > (std::numeric_limits<std::size_t>::max() - METADATA_BYTES) / BYTES_PER_SOURCE_BYTE) {
    return std::unexpected(portals::SourceError::PAGE_TOO_LARGE);
  }
  const auto workBytes = METADATA_BYTES + sourceBytes * BYTES_PER_SOURCE_BYTE;
  if (workBytes > maxBytes) {
    return std::unexpected(portals::SourceError::PAGE_TOO_LARGE);
  }
  return budget->reserve({workBytes, 0, 1, 0});
}

std::expected<void, portals::SourceError> appendSemanticRuns(portals::TextAnnotationBuilder &builder,
                                                             std::string_view text, std::span<const CodeToken> tokens,
                                                             std::stop_token stop) {
  std::array<std::optional<std::uint32_t>, static_cast<std::size_t>(CodeToken::DIFF_HEADER) + 1> interned{};
  for (std::size_t begin = 0; begin < text.size();) {
    if (stop.stop_requested()) {
      return std::unexpected(portals::SourceError::CANCELLED);
    }
    const auto role = tokens[begin];
    auto end = begin + syntax::characterWidth(text, begin);
    while (end < text.size() && tokens[end] == role) {
      end += syntax::characterWidth(text, end);
    }
    const auto semantic = codeAnnotationRole(role);
    if (!semantic.key.empty()) {
      auto &index = interned[static_cast<std::size_t>(role)];
      if (!index) {
        auto admitted = builder.internRole(semantic.key, semantic.fallback);
        if (!admitted) {
          return std::unexpected(admitted.error());
        }
        index = *admitted;
      }
      auto appended = builder.append({begin, end - begin, *index});
      if (!appended) {
        return std::unexpected(appended.error());
      }
    }
    begin = end;
  }
  return {};
}

} // namespace

std::expected<std::shared_ptr<const portals::TextAnnotations>, portals::SourceError>
annotateCodeRegion(std::string_view text, std::string_view languageName, const CodeAnnotationContext &context,
                   std::shared_ptr<portals::SourceBudget> budget, const CodeAnnotationOptions &options,
                   std::stop_token stop) {
  using portals::SourceError;
  const auto *language = syntax::findLanguage(languageName);
  if (!budget || !language || context.region == 0 || options.maxSourceBytes == 0 || options.maxRuns == 0 ||
      options.maxResultBytes == 0 || options.maxBridgeBytes == 0 ||
      options.maxSourceBytes >= static_cast<std::size_t>(std::numeric_limits<Sci_Position>::max())) {
    return std::unexpected(SourceError::INVALID_ARGUMENT);
  }
  if (text.size() > options.maxSourceBytes) {
    return std::unexpected(SourceError::PAGE_TOO_LARGE);
  }
  if (stop.stop_requested()) {
    return std::unexpected(SourceError::CANCELLED);
  }
  try {
    auto work = reserveLexicalBridge(budget, text.size(), options.maxBridgeBytes);
    if (!work) {
      return std::unexpected(work.error());
    }
    auto snapshot = annotationSnapshot(text, *language, context, budget, options);
    if (!snapshot) {
      return std::unexpected(snapshot.error());
    }
    if (stop.stop_requested()) {
      return std::unexpected(SourceError::CANCELLED);
    }
    std::vector<CodeToken> tokens;
    if (!lexicalTokens((*snapshot)->text(), *language, tokens)) {
      return std::unexpected(SourceError::UNSUPPORTED);
    }
    if (stop.stop_requested()) {
      return std::unexpected(SourceError::CANCELLED);
    }
    auto builder = portals::TextAnnotationBuilder::create(*snapshot);
    if (!builder) {
      return std::unexpected(builder.error());
    }
    if (auto appended = appendSemanticRuns(*builder, (*snapshot)->text(), tokens, stop); !appended) {
      return std::unexpected(appended.error());
    }
    return builder->finish({0, text.size(), portals::DocumentSyntaxAccuracy::EXACT, true});
  } catch (const std::bad_alloc &) {
    return std::unexpected(SourceError::NO_MEMORY);
  } catch (const ReaderError &) {
    return std::unexpected(SourceError::CALLBACK_FAILED);
  }
}

void highlightCode(Document &document, const SyntaxOptions &options) {
  if (options.maxBlockBytes == 0 || options.maxProbeBytes == 0 || options.maxTokenRuns == 0 ||
      options.maxAnnotationBytes == 0 || options.maxSharedBytes == 0 ||
      options.maxBlockBytes >= static_cast<std::size_t>(std::numeric_limits<Sci_Position>::max()) ||
      (options.mode != SyntaxMode::AUTO && options.mode != SyntaxMode::AUTHOR && options.mode != SyntaxMode::OFF) ||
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
  const auto resource = portals::ModelResource::create();
  if (!resource) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Syntax source identity exhausted");
  }
  portals::SourceBudgetOptions sharedOptions;
  sharedOptions.maxBytes = options.maxSharedBytes;
  std::shared_ptr<portals::SourceBudget> budget;
  if (options.mode == SyntaxMode::AUTO) {
    auto admitted = portals::SourceBudget::create(sharedOptions);
    if (!admitted) {
      if (admitted.error() == portals::SourceError::NO_MEMORY) {
        throw std::bad_alloc{};
      }
      return;
    }
    budget = *admitted;
  }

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

    CodeAnnotationOptions regionOptions;
    regionOptions.maxSourceBytes = options.maxBlockBytes;
    regionOptions.maxResultBytes = options.maxSharedBytes;
    regionOptions.maxBridgeBytes = options.maxSharedBytes;
    // The global published-span limit is checked by stageRegion, after synthetic separators are skipped.
    regionOptions.maxRuns = std::max(std::size_t{1}, region.text.size());
    const CodeAnnotationContext context{*resource, resource->identity, 1, region.first + 1};
    const auto annotations = annotateCodeRegion(region.text, selection.language->name, context, budget, regionOptions);
    if (!annotations) {
      if (annotations.error() == portals::SourceError::NO_MEMORY) {
        throw std::bad_alloc{};
      }
      if (annotations.error() == portals::SourceError::CALLBACK_FAILED) {
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Syntax lexer failed to classify the bounded code region");
      }
      continue;
    }
    // Synthetic separators and malformed cross-span scalar boundaries never become book ranges.
    if (!checkedRegionMapping(document, region, *(*annotations)->snapshot())) {
      continue;
    }

    std::vector<StyledParagraph> staged;
    std::size_t usedRuns{}, usedBytes{};

    if (!stageRegion(document, region, **annotations, remainingRuns, remainingBytes, staged, usedRuns, usedBytes)) {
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
