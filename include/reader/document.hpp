// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/text_encoding.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace portals {
struct CodeLanguageProfile;
}

namespace reader {
/** @brief Supported local book containers and standalone source formats. */
enum class BookFormat {
  FB2,
  FB2_ZIP,
  EPUB,
  CBZ,
  IMAGE_FOLDER,
  MOBI,
  TEXT,     ///< Standalone decoded plain text.
  MARKDOWN, ///< Standalone native Markdown.
  HTML,     ///< Standalone tolerant HTML.
  XHTML,    ///< Standalone XML-parsed XHTML.
  DOCX,     ///< Native WordprocessingML package.
  ODT,      ///< Native OpenDocument text package.
  RTF,      ///< Native Rich Text Format stream.
  CBR,      ///< RAR4/RAR5 raster-page archive, recognized by contents.
  CB7,      ///< 7z raster-page archive, recognized by contents.
  PDF,      ///< Native fixed-layout Portable Document Format pages.
  DJVU,     ///< Native DjVu fixed-page images.
  DOC,      ///< Native Word 97-2003 binary document.
  CHM,      ///< Native compiled HTML help book.
  SOURCE,   ///< Standalone source text loaded literally with a retained filename language hint.
  CSV,      ///< Bounded comma-delimited table, displayed through a finite record window.
  TSV       ///< Bounded tab-delimited table, displayed through a finite record window.
};

/** @brief Paragraph construction for plain text files. */
enum class TextMode {
  REFLOW,  ///< Join adjacent nonblank source lines into a paragraph.
  LITERAL, ///< Preserve each logical line, spaces and tabs; final LF is a terminator.
  AUTO     ///< Preserve source lines and whitespace, like LITERAL, with automatic provenance.
};

/** @brief Effective plain-text layout and whether it was chosen automatically. */
struct TextLayoutInfo {
  TextMode mode{TextMode::REFLOW}; ///< Effective REFLOW or LITERAL mode.
  bool automatic{};                ///< True when the caller requested AUTO.
};

/** @brief Decoding and layout choices for standalone textual sources. */
struct LoadOptions {
  TextEncoding textEncoding{TextEncoding::AUTO}; ///< TXT/Markdown/HTML/source; XHTML uses its XML encoding.
  TextMode textMode{TextMode::AUTO};             ///< Applies only to plain text files; standalone source is literal.
  TextDetectionOptions detection{};              ///< Used only by automatic standalone text decoding.
};

/** @brief Paragraph alignment in terminal cells. */
enum class Alignment {
  LEFT,
  CENTER,
  RIGHT,
  JUSTIFY
};

/** @brief Observable application failure category. */
enum class ErrorCode {
  IO_ERROR,
  INVALID_DOCUMENT,
  UNSUPPORTED_FORMAT,
  UNSUPPORTED_DRM,
  LIMIT_EXCEEDED,
  INVALID_IMAGE
};

/** @brief Owning diagnostic propagated to the CLI or the UI error dialog. */
class ReaderError : public std::runtime_error {
public:
  /** @param code Failure category. @param message Owning human-readable diagnostic. */
  ReaderError(ErrorCode code, std::string message) : std::runtime_error(std::move(message)), code(code) {
  }

  ErrorCode code; ///< Category independent of the message text.
};

/** @brief Invalid text byte sequence or mismatched BOM; an explicit encoding may be retried.
 * Binary NUL, invalid decoding options and resource failures use ReaderError instead.
 */
class TextEncodingError final : public ReaderError {
public:
  /** @param message Owning diagnostic for the failed decoding attempt.
   * @param suggestion Optional candidate for explicit user review, never an automatic acceptance.
   */
  explicit TextEncodingError(std::string message, std::optional<TextEncoding> suggestion = {})
      : ReaderError(ErrorCode::INVALID_DOCUMENT, std::move(message)), suggestion(suggestion) {
  }

  std::optional<TextEncoding> suggestion; ///< Optional detector candidate, not an asserted correct encoding.
};

/** @brief Theme-independent lexical roles; NONE means no syntax annotation. */
enum class CodeToken {
  NONE,
  TEXT,
  KEYWORD,
  TYPE,
  FUNCTION,
  VARIABLE,
  STRING,
  NUMBER,
  COMMENT,
  OPERATOR,
  PUNCTUATION,
  PREPROCESSOR,
  TAG,
  ATTRIBUTE,
  PROMPT,
  OUTPUT,
  ERROR,
  DIFF_ADDED,   ///< Added source lines in a diff.
  DIFF_REMOVED, ///< Removed source lines in a diff.
  DIFF_HEADER   ///< Diff file and hunk headers.
};

/** @brief Evidence used to select a code language. */
enum class CodeLanguageSource {
  NONE,
  AUTHOR,
  OVERRIDE,
  HEADING,
  CONTENT,
  FAMILY,
  BOOK_TITLE,
  FILENAME ///< Retained hint came from a standalone source filename or extension.
};

/** @brief One owning UTF-8 inline text run. */
struct Span {
  std::string text; ///< Logical UTF-8; terminal controls are sanitized before display.
  bool bold{};      ///< Bold presentation.
  bool italic{};    ///< Italic presentation.
  bool underline{}; ///< Explicit underline, e.g. a hyperlink.
  std::string link; ///< Internal target key or retained address for inspection; empty for ordinary text.
  bool code{};      ///< Inline code/legacy teletype contrast; whitespace preservation is separate.
  CodeToken authoredToken{CodeToken::NONE}; ///< Token role explicitly marked by the source book.
  CodeToken token{CodeToken::NONE};         ///< Effective presentation role after optional highlighting.
};

/** @brief Source-independent paragraph geometry, adapted to terminal reflow.
 * Horizontal values are fractions of the full text viewport width. The signed
 * first-line indent is added to the left inset; negative values create hanging
 * paragraphs. Vertical values are nominal text rows. Layout clamps insets to
 * preserve readable text and caps spacing using LayoutOptions.
 */
struct ParagraphGeometry {
  double leftInset{};       ///< Block inset from the left viewport edge.
  double rightInset{};      ///< Block inset from the right viewport edge.
  double firstLineIndent{}; ///< Additional first-row indent relative to the block.
  double spaceBefore{};     ///< Requested blank rows before the paragraph.
  double spaceAfter{};      ///< Requested blank rows after the paragraph.
  /** @param other Geometry value to compare. @return Whether every component is equal. */
  bool operator==(const ParagraphGeometry &other) const = default;
};

/** @brief One table cell referencing canonical paragraph UTF-8 bytes.
 * Ranges exclude the canonical separators between cells. Presentation may wrap
 * or align cells independently without changing searchable paragraph text.
 */
struct TableCell {
  std::size_t begin{};                  ///< First cell byte in paragraphLayoutText() output.
  std::size_t end{};                    ///< First excluded byte; empty cells have equal offsets.
  Alignment alignment{Alignment::LEFT}; ///< Authored column alignment.
  unsigned preferredCells{1};           ///< Bounded shared column-width hint; actual layout measures graphemes.
};

/** @brief Authored structural purpose; AUTO leaves policy to the document format. */
enum class ParagraphRole {
  AUTO,   ///< No explicit structural role was declared.
  PROSE,  ///< Ordinary reflowable paragraph.
  VERSE,  ///< Authored poetry or verse; preserve its deliberate geometry.
  CAPTION ///< Caption or attribution, separate from ordinary prose.
};

/** @brief Presence of authored geometry, including an explicit zero value. */
struct ParagraphGeometryPresence {
  bool leftInset{};       ///< The source specified a left inset.
  bool rightInset{};      ///< The source specified a right inset.
  bool firstLineIndent{}; ///< The source specified a first-line indent.
  bool spaceBefore{};     ///< The source specified spacing before this paragraph.
  bool spaceAfter{};      ///< The source specified spacing after this paragraph.
};

/** @brief A paragraph or heading before terminal reflow. */
struct Paragraph {
  std::vector<Span> spans;            ///< Owning rich-text runs.
  std::optional<Alignment> alignment; ///< Document alignment; null uses reader preference.
  unsigned heading{};                 ///< Zero for body text, positive for heading level.
  bool preformatted{};                ///< Preserve authored line breaks and indentation during layout.
  std::size_t codeGroup{};            ///< Nonzero identity shared by a contiguous source code region.
  bool codeCandidate{};               ///< Region requires content evidence before treating it as code.
  std::string codeLanguage;   ///< Retained language hint (book-supplied or standalone filename), empty if absent.
  std::string syntaxLanguage; ///< Selected language/family; empty when highlighting is inactive.
  CodeLanguageSource languageSource{CodeLanguageSource::NONE}; ///< Effective selection provenance.
  ParagraphGeometry geometry{}; ///< Optional source insets/spacing; zero preserves the normal reflow.
  CodeLanguageSource codeLanguageHintSource{
    CodeLanguageSource::AUTHOR}; ///< Retained provenance of codeLanguage; ignored when codeLanguage is empty.
  const portals::CodeLanguageProfile
    *codeProfile{}; ///< Static shared profile selected for asynchronous code refinement.
  CodeLanguageSource codeProfileSource{
    CodeLanguageSource::NONE};        ///< Selection provenance independent of published tokens.
  unsigned quoteDepth{};              ///< Nested quotation levels, rendered outside searchable text.
  unsigned listIndent{};              ///< Total continuation indent in terminal cells, including ancestor items.
  std::string listMarker;             ///< First-paragraph item marker; display-only, empty on continuation paragraphs.
  std::size_t tableGroup{};           ///< Nonzero identity shared by contiguous rows of one table.
  bool tableHeader{};                 ///< Header row; cell spans also retain authored emphasis.
  std::vector<TableCell> tableCells;  ///< Ordered cell ranges into owning canonical spans.
  std::vector<unsigned> quoteIndents; ///< List-only inset at each quotation entrance, outermost first.
  std::optional<std::uint64_t> sourceByteOffset; ///< Original Markdown byte position of the first authored text.
  unsigned listMarkerOffset{}; ///< Absolute gutter cell for the first item marker, including ancestor quotes.
  ParagraphRole role{ParagraphRole::AUTO};      ///< Structural role retained from the source, without content guessing.
  ParagraphGeometryPresence authoredGeometry{}; ///< Distinguishes authored zero from unspecified geometry.
  std::string
    language; ///< Declared natural-language tag; empty inherits Document::language, unrelated to code language.
};

/** @brief A block illustration referencing a resource in Document::resources. */
struct ImageBlock {
  std::string resource;    ///< Document-local resource key.
  std::string alternative; ///< Plain-text alternative when images are disabled/unavailable.
};

using Block = std::variant<Paragraph, ImageBlock>; ///< Owning block-level document stream.

/** @brief Encoded image resource; decoded lazily by the renderer. */
struct Resource {
  std::vector<std::uint8_t> bytes; ///< Encoded payload, not a borrowed parser buffer.
  std::string mediaType;           ///< Declared or inferred media type.
};

/** @brief One original/fallback table-of-contents entry. */
struct ContentsEntry {
  std::string title;  ///< Plain UTF-8 caption.
  std::string target; ///< Canonical key in Document::anchors.
  unsigned depth{};   ///< Zero-based nesting depth.
};

/** @brief FB2 block addressing with metadata covers and authored blank rows. */
inline constexpr std::uint32_t FB2_BLOCK_LAYOUT_VERSION{1};

/** @brief Owning format-independent book. No parser or file handle escapes loading. */
struct Document {
  std::filesystem::path source;                         ///< Original local source path.
  BookFormat format{BookFormat::FB2};                   ///< Detected container.
  std::string title;                                    ///< UTF-8 title.
  std::string author;                                   ///< UTF-8 author when available.
  std::vector<Block> blocks;                            ///< Reading order, including spine order for EPUB.
  std::unordered_map<std::string, Resource> resources;  ///< Only document-local resources.
  std::vector<ContentsEntry> contents;                  ///< Explicit contents when available; headings as fallback.
  std::unordered_map<std::string, std::size_t> anchors; ///< Canonical internal link -> source block index.
  std::optional<TextLayoutInfo> textLayout;             ///< Effective TXT/source layout; absent for other formats.
  std::optional<TextDecodingInfo> textDecoding; ///< Effective standalone text/source decoding; absent for containers.
  std::uint32_t blockLayoutVersion{}; ///< Parser revision for persisted logical block addresses; zero is legacy.
  std::vector<std::size_t> legacyBlockIndices; ///< Previous parser block index to current index; absent otherwise.
  std::string language; ///< Declared BCP-47 natural-language tag; empty when the document does not declare one.
};

/** @brief Explicit loader/decoder resource limits, separate from process RSS. */
struct Limits {
  std::size_t maxFileBytes{64 * 1024 * 1024};      ///< Maximum input container bytes.
  std::size_t maxExpandedBytes{128 * 1024 * 1024}; ///< Aggregate decoded archive/content bytes.
  std::size_t maxImageBytes{16 * 1024 * 1024};     ///< Maximum encoded image bytes.
  std::size_t maxImagePixels{16 * 1024 * 1024};    ///< Maximum decoded image pixels.
  std::size_t maxBlocks{500000};                   ///< Maximum logical blocks.
  std::size_t maxLayoutRows{1000000};              ///< Maximum retained terminal rows.
  std::size_t maxStyleBytes{4 * 1024 * 1024};      ///< Cumulative CSS bytes per parsed document; zero disables CSS.
  std::size_t maxStyleRules{4096};                 ///< CSS blocks/selector alternatives per document.
  std::size_t maxStyleSelectorBytes{512};          ///< Maximum CSS selector/prelude byte length.
  std::size_t maxStyleMatchSteps{4 * 1024 * 1024}; ///< Cumulative CSS parser/matcher work per document.
  std::size_t maxStyleSheets{64}; ///< Maximum stylesheet inputs per document and unique cached book sheets.
  std::size_t maxTextParagraphBytes{
    1024 * 1024}; ///< Decoded bytes per plain/Markdown/Office paragraph; renderer/search bounds are separate.
  std::size_t maxRtfWorkEvents{8 * 1024 * 1024};  ///< RTF control/group visits across parsing passes; zero rejects RTF.
  std::size_t maxDocDirectoryEntries{100000};     ///< Maximum compound-file directory records inspected.
  std::size_t maxDocWorkEvents{8 * 1024 * 1024};  ///< Independent compound-chain and Word parser work bounds.
  std::size_t maxChmEntries{100000};              ///< Maximum CHM directory entries.
  std::size_t maxChmIndexBytes{64 * 1024 * 1024}; ///< Maximum CHM directory/index bytes.
  std::size_t maxChmWorkUnits{512 * 1024 * 1024}; ///< Separate cumulative archive, LZX and book-processing work caps.
};

/** @param path Supported local book or standalone text document. @param limits Resource caps.
 * @return Fully owning book, or throws ReaderError/std::bad_alloc; no partial book is returned.
 */
Document loadBook(const std::filesystem::path &path, const Limits &limits = {});
/** @param path Local input book. @param limits Independent resource caps.
 * @param options Explicit standalone text decoding/paragraph policy; container formats retain their own rules.
 * @return Fully owning book or ReaderError/std::bad_alloc, without a partial published document.
 */
Document loadBook(const std::filesystem::path &path, const Limits &limits, const LoadOptions &options);
/** @param format Container identity. @return Stable display name. */
std::string_view formatName(BookFormat format) noexcept;
} // namespace reader
