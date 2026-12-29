// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "code_group_syntax.hpp"
#include "native_graphics.hpp"
#include "reader/book_layout.hpp"
#include <portals/text.hpp>
#include <reader/image.hpp>
#include <reader/portals_document.hpp>
#include <reader/syntax_annotations.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iterator>
#include <limits>
#include <thread>
#include <utility>

namespace reader {
namespace {
using namespace portals;
constexpr std::size_t OWNER_ALLOWANCE = 4096;
constexpr std::size_t LINK_INDEX_OWNER_ALLOWANCE = 128;
constexpr std::size_t CODE_WINDOW_BYTES = 64 * 1024;
constexpr std::size_t CODE_RUNS = 128;
constexpr std::uint64_t RAW_TABLE_CURSOR = std::uint64_t{1} << 63;

bool addBytes(std::size_t &total, std::size_t count, std::size_t width = 1) {
  if (count > (std::numeric_limits<std::size_t>::max() - total) / width) {
    return false;
  }
  total += count * width;
  return true;
}

std::optional<std::size_t> retainedBytes(const Document &document) {
  std::size_t bytes = OWNER_ALLOWANCE;
  const auto text = [&](const std::string &value) {
    return addBytes(bytes, value.capacity() + 1);
  };
  if (!addBytes(bytes, document.source.native().capacity() + 1, sizeof(std::filesystem::path::value_type)) ||
      !text(document.title) || !text(document.author) || !text(document.language) ||
      !addBytes(bytes, document.blocks.capacity(), sizeof(Block)) ||
      !addBytes(bytes, document.contents.capacity(), sizeof(ContentsEntry)) ||
      !addBytes(bytes, document.resources.bucket_count() + document.anchors.bucket_count(), sizeof(void *))) {
    return {};
  }
  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      if (!addBytes(bytes, paragraph->spans.capacity(), sizeof(Span)) || !text(paragraph->codeLanguage) ||
          !text(paragraph->language) || !text(paragraph->syntaxLanguage) || !text(paragraph->listMarker) ||
          !addBytes(bytes, paragraph->tableCells.capacity(), sizeof(TableCell)) ||
          !addBytes(bytes, paragraph->quoteIndents.capacity(), sizeof(unsigned))) {
        return {};
      }
      for (const auto &span : paragraph->spans) {
        if (!text(span.text) || !text(span.link)) {
          return {};
        }
      }
    } else {
      const auto &image = std::get<ImageBlock>(block);
      if (!text(image.resource) || !text(image.alternative)) {
        return {};
      }
    }
  }
  for (const auto &[key, resource] : document.resources) {
    if (!text(key) || !text(resource.mediaType) || !addBytes(bytes, resource.bytes.capacity()) ||
        !addBytes(bytes, 1, sizeof(decltype(document.resources)::value_type) + 4 * sizeof(void *))) {
      return {};
    }
  }
  for (const auto &[key, block] : document.anchors) {
    (void)block;
    if (!text(key) || !addBytes(bytes, 1, sizeof(decltype(document.anchors)::value_type) + 4 * sizeof(void *))) {
      return {};
    }
  }
  for (const auto &entry : document.contents) {
    if (!text(entry.title) || !text(entry.target)) {
      return {};
    }
  }
  return bytes;
}

struct LinkEntry {
  std::size_t block;
  std::size_t firstSpan;
  std::size_t spanCount;
};

bool beginsLink(const Paragraph &paragraph, std::size_t index) noexcept {
  const auto &address = paragraph.spans[index].link;

  return !address.empty() && (!index || paragraph.spans[index - 1].link != address);
}

// Validate scalar encoding before in-place canonicalization; no repair or extra buffer is used.
bool canonicalize(std::string &text, bool preformatted) {
  std::size_t out{};
  for (std::size_t at = 0; at < text.size();) {
    const auto first = static_cast<unsigned char>(text[at]);
    const std::size_t count = first < 0x80                     ? 1
                              : first >= 0xC2 && first <= 0xDF ? 2
                              : first >= 0xE0 && first <= 0xEF ? 3
                              : first >= 0xF0 && first <= 0xF4 ? 4
                                                               : 0;
    if (!count || count > text.size() - at) {
      return false;
    }
    std::uint32_t scalar = first & (count == 1 ? 0x7F : count == 2 ? 0x1F : count == 3 ? 0x0F : 7);
    for (std::size_t index = 1; index < count; ++index) {
      const auto next = static_cast<unsigned char>(text[at + index]);
      if ((next & 0xC0) != 0x80) {
        return false;
      }
      scalar = (scalar << 6) | (next & 0x3F);
    }
    if ((count == 2 && scalar < 0x80) || (count == 3 && scalar < 0x800) || (count == 4 && scalar < 0x10000) ||
        scalar > 0x10FFFF || (scalar >= 0xD800 && scalar <= 0xDFFF)) {
      return false;
    }
    const bool separator = preformatted && (scalar == '\n' || scalar == '\t');
    if (!separator && (scalar < 0x20 || (scalar >= 0x7F && scalar <= 0x9F))) {
      text[out++] = ' ';
    } else {
      for (std::size_t index = 0; index < count; ++index) {
        text[out++] = text[at + index];
      }
    }
    at += count;
  }
  text.resize(out);
  return true;
}

CellStyle paper(const ThemePalette &palette) {
  return {.foreground = palette.foreground, .background = palette.background};
}

CellStyle spanStyle(const Paragraph &paragraph, const Span &span, bool selected, const ThemePalette &palette,
                    BookFormat format, CodeToken computed = CodeToken::NONE) {
  auto style = paper(palette);

  if (paragraph.tableHeader) {
    style.foreground = palette.accent;
  }

  if ((paragraph.preformatted && format != BookFormat::TEXT) || !paragraph.syntaxLanguage.empty() || span.code ||
      span.token != CodeToken::NONE) {
    style.background = palette.codeSurface;
  }

  if (span.code) {
    style.foreground = palette.inlineCode;
  }

  const bool authoredActive = span.authoredToken != CodeToken::NONE && span.token != CodeToken::NONE;
  const auto effective = computed == CodeToken::NONE ? span.token : authoredActive ? span.authoredToken : computed;
  const auto token = static_cast<std::size_t>(effective);

  if (effective != CodeToken::NONE && token < palette.codeColors.size()) {
    style.foreground = palette.codeColors[token];
  }

  style.bold = span.bold || paragraph.tableHeader;
  style.italic = span.italic;
  style.underline = span.underline || !span.link.empty();

  if (!span.link.empty()) {
    style.foreground = palette.accent;
  }

  if (selected) {
    style.foreground = palette.searchForeground;
    style.background = palette.searchBackground;
    style.bold = true;
  }

  return style;
}

MixedParagraphStructure paragraphStructure(const Paragraph &paragraph, BookFormat format) {
  MixedParagraphStructure result;

  result.quoteDepth = paragraph.quoteDepth;
  std::copy(paragraph.quoteIndents.begin(), paragraph.quoteIndents.end(), result.quoteIndents.begin());
  result.firstLineMarkerOffset = paragraph.listMarkerOffset;
  result.contentIndent = paragraph.listIndent;
  result.markerBytes = static_cast<std::uint8_t>(paragraph.listMarker.size());
  std::copy(paragraph.listMarker.begin(), paragraph.listMarker.end(), result.firstLineMarker.begin());
  result.markSoftWrap = paragraph.preformatted && format == BookFormat::MARKDOWN;

  return result;
}

bool hasParagraphStructure(const Paragraph &paragraph, BookFormat format) {
  return paragraph.quoteDepth || paragraph.listIndent || !paragraph.listMarker.empty() ||
         (paragraph.preformatted && format == BookFormat::MARKDOWN);
}

MixedParagraphFormat paragraphFormat(const Document &document, std::size_t block,
                                     const PortalsDocumentPresentation &presentation,
                                     std::span<const BookParagraphTraits> traits) {
  const auto &paragraph = std::get<Paragraph>(document.blocks[block]);
  const auto format = document.format;
  const auto &palette = presentation.palette;
  const auto effective =
    bookParagraphPresentation(document, block, presentation.tableViewportColumns, presentation.alignment,
                              presentation.bookStyle ? &*presentation.bookStyle : nullptr, traits);
  MixedParagraphFormat result;
  result.wrap = paragraph.preformatted ? MixedParagraphWrap::PREFORMATTED : MixedParagraphWrap::WORD;
  result.spanPolicy = MixedSpanPolicy::CLUSTER_FIRST;
  switch (effective.hyphenation) {
  case HyphenationMode::ENGLISH:
    result.hyphenation = portals::TextHyphenationLanguage::ENGLISH_US;
    break;
  case HyphenationMode::RUSSIAN:
    result.hyphenation = portals::TextHyphenationLanguage::RUSSIAN;
    break;
  default:
    result.hyphenation = portals::TextHyphenationLanguage::NONE;
    break;
  }

  if (paragraph.codeGroup != 0 || !paragraph.syntaxLanguage.empty() ||
      (paragraph.preformatted && format != BookFormat::TEXT)) {
    result.rowBackground = palette.codeSurface;
  }
  switch (effective.alignment) {
  case Alignment::LEFT:
    result.alignment = MixedParagraphAlignment::LEFT;
    break;
  case Alignment::CENTER:
    result.alignment = MixedParagraphAlignment::CENTER;
    break;
  case Alignment::RIGHT:
    result.alignment = MixedParagraphAlignment::RIGHT;
    break;
  case Alignment::JUSTIFY:
    result.alignment = MixedParagraphAlignment::JUSTIFY;
    break;
  }
  result.leftInset = effective.geometry.leftInset;
  result.rightInset = effective.geometry.rightInset;
  result.firstLineIndent = effective.geometry.firstLineIndent;
  result.spaceBefore = effective.geometry.spaceBefore;
  result.spaceAfter = effective.geometry.spaceAfter;
  return result;
}

std::size_t paragraphBytes(const Paragraph &paragraph) {
  std::size_t bytes{};
  for (const auto &span : paragraph.spans) {
    if (!addBytes(bytes, span.text.size())) {
      return std::numeric_limits<std::size_t>::max();
    }
  }
  return bytes;
}

struct DocumentOwner {
  SourceCredit credit;
  std::unique_ptr<Document> document;
};

struct PresentationOwner {
  SourceCredit credit;
  PortalsDocumentPresentation value;
  std::uint64_t revision{1};
};
} // namespace

namespace detail {
/** @brief UI-copy lifetime token independent of worker-retained source state.
 * Its last release cancels before a worker can become the final state owner.
 */
struct PortalsCodeOwner {
  SourceCredit credit; ///< Own metadata allowance, retained until the cancellation target is released.
  std::shared_ptr<CodeGroupSyntaxCache> code; ///< Light cache metadata; heavy values remain in worker storage.

  ~PortalsCodeOwner() {
    code->cancel();
  }
};

struct PortalsDocumentState {
  SourceCredit credit;
  SourceCredit linkCredit;
  SourceCredit traitsCredit;
  // The exact array retires before its admission credit; entries own no document strings.
  std::unique_ptr<LinkEntry[]> links;
  // Declared after its credit so it retires before that credit.
  std::unique_ptr<BookParagraphTraits[]> traits;
  std::size_t linkCount{};
  std::shared_ptr<SourceBudget> root;
  std::shared_ptr<const Document> document;
  std::shared_ptr<RasterContext> raster;
  NativeGraphics nativeGraphics;
  std::unique_ptr<ImageStore> images;
  std::atomic<std::shared_ptr<const PresentationOwner>> current;
  Limits limits;
  std::atomic<bool> unavailableImages{};
  std::shared_ptr<CodeGroupSyntaxCache> code;
  std::optional<SourceError> codeAdmissionError;
  bool codeEnabled{};
  std::uint64_t servicedCodeEpoch{};
  ModelResource resource;
  std::thread::id owner{std::this_thread::get_id()};
};
} // namespace detail

namespace {
using State = detail::PortalsDocumentState;

// A candidate's visual kind is known only after preparation on the worker.
// Avoid preparing off-screen blocks solely to populate optional context hints.
bool mayRenderNativeBlock(const State &state, const PresentationOwner &presentation, std::size_t block) {
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS || READER_ENABLE_NATIVE_CHEMISTRY
  if (state.document->format != BookFormat::MARKDOWN || !presentation.value.renderedBlocks ||
      presentation.value.graphicViewportWidth <= 0 || presentation.value.graphicFontHeight <= 0)
    return false;
  const auto *paragraph = std::get_if<Paragraph>(&state.document->blocks[block]);
  if (!paragraph || !paragraph->preformatted)
    return false;
#  if READER_ENABLE_NATIVE_MATH
  if (paragraph->codeLanguage == "math")
    return true;
#  endif
#  if READER_ENABLE_NATIVE_CHEMISTRY
  if (paragraph->codeLanguage == "math" || paragraph->codeLanguage == "chemfig")
    return true;
#  endif
#  if READER_ENABLE_NATIVE_DIAGRAMS
  if (paragraph->codeLanguage == "mermaid")
    return true;
#  endif
#  if READER_ENABLE_NATIVE_PLOTS
  if (paragraph->codeLanguage == "plot")
    return true;
#  endif
#else
  (void)state;
  (void)presentation;
  (void)block;
#endif
  return false;
}

std::expected<MixedAnchor, SourceError> blockAnchor(const State &state, const PresentationOwner &presentation,
                                                    std::size_t block, std::uint64_t offset) {
  if (block >= state.document->blocks.size()) {
    return std::unexpected(SourceError::ROW_NOT_FOUND);
  }
  const RowId row{block + 1, 1};
  MixedAnchor result{state.resource, presentation.revision, MixedTextPosition{row, offset}};
  if (const auto *paragraph = std::get_if<Paragraph>(&state.document->blocks[block])) {
    if (offset > paragraphBytes(*paragraph)) {
      return std::unexpected(SourceError::INVALID_CURSOR);
    }
  } else if (presentation.value.images) {
    result.position = MixedImagePosition{row, 0};
  } else if (offset > std::get<ImageBlock>(state.document->blocks[block]).alternative.size()) {
    return std::unexpected(SourceError::INVALID_CURSOR);
  }
  return result;
}

std::expected<std::uint64_t, SourceError> boundary(const State &state, const Paragraph *paragraph,
                                                   std::string_view alternative, std::uint64_t offset, bool round,
                                                   std::stop_token stop) {
  const auto size = paragraph ? paragraphBytes(*paragraph) : alternative.size();
  if (stop.stop_requested()) {
    return std::unexpected(SourceError::CANCELLED);
  }
  if (offset > size || size > state.limits.maxTextParagraphBytes) {
    return std::unexpected(SourceError::INVALID_CURSOR);
  }
  if (offset == 0 || offset == size) {
    return offset;
  }
  std::size_t segmentBegin{};
  auto segmentEnd = size;

  if (paragraph && !paragraph->tableCells.empty()) {
    const auto cell = std::lower_bound(paragraph->tableCells.begin(), paragraph->tableCells.end(), offset,
                                       [](const TableCell &value, std::uint64_t position) {
                                         return value.end < position;
                                       });

    if (cell != paragraph->tableCells.end()) {
      if (offset >= cell->begin) {
        segmentBegin = cell->begin;
        segmentEnd = cell->end;
      } else {
        segmentBegin = cell == paragraph->tableCells.begin() ? 0 : std::prev(cell)->end;
        segmentEnd = cell->begin;
      }
    } else {
      segmentBegin = paragraph->tableCells.back().end;
    }

    // Cell boundaries reset Unicode context even when a leading combining mark
    // would otherwise attach to a canonical separator outside the cell.
    if (offset == segmentBegin || offset == segmentEnd) {
      return offset;
    }
  }

  const auto segmentBytes = segmentEnd - segmentBegin;
  std::size_t bytes = OWNER_ALLOWANCE;

  // Geometric vector growth can temporarily retain both old and new grapheme arrays.
  if (!addBytes(bytes, segmentBytes, 4 * sizeof(Grapheme) + 3)) {
    return std::unexpected(SourceError::PAGE_TOO_LARGE);
  }

  auto credit = state.root->reserve({bytes});

  if (!credit) {
    return std::unexpected(credit.error());
  }

  std::string text;

  text.reserve(segmentBytes);

  if (paragraph) {
    std::size_t spanBegin{};

    for (const auto &span : paragraph->spans) {
      if (stop.stop_requested()) {
        return std::unexpected(SourceError::CANCELLED);
      }

      const auto begin = std::max(spanBegin, segmentBegin);
      const auto end = std::min(spanBegin + span.text.size(), segmentEnd);

      if (begin < end) {
        text.append(span.text, begin - spanBegin, end - begin);
      }

      spanBegin += span.text.size();

      if (spanBegin >= segmentEnd) {
        break;
      }
    }
  } else {
    text.assign(alternative);
  }
  TextLimits textLimits;
  textLimits.max_input_bytes = state.limits.maxTextParagraphBytes;
  textLimits.max_graphemes = state.limits.maxTextParagraphBytes;
  auto measured = GraphemeText::from(text, {}, textLimits);
  if (!measured) {
    return std::unexpected(SourceError::INVALID_CURSOR);
  }
  std::uint64_t preceding = segmentBegin;
  for (const auto &cluster : measured->graphemes()) {
    if (segmentBegin + cluster.byte_begin == offset) {
      return offset;
    }
    if (segmentBegin + cluster.byte_begin > offset) {
      break;
    }
    preceding = segmentBegin + cluster.byte_begin;
  }
  return round ? std::expected<std::uint64_t, SourceError>{preceding} : std::unexpected(SourceError::INVALID_CURSOR);
}

std::expected<RasterImage, SourceError> documentImage(State &state, const ImageBlock &image, std::stop_token stop) {
  std::size_t scratchBytes = OWNER_ALLOWANCE;
  if (!addBytes(scratchBytes, image.resource.size(), 4)) {
    return std::unexpected(SourceError::PAGE_TOO_LARGE);
  }
  auto scratch = state.root->reserve({scratchBytes});
  if (!scratch) {
    return std::unexpected(scratch.error());
  }
  try {
    auto decoded = state.images->decode(image.resource);
    if (stop.stop_requested()) {
      return std::unexpected(SourceError::CANCELLED);
    }
    auto raster = state.raster->copyRgb({{decoded->size.width, decoded->size.height},
                                         static_cast<std::size_t>(decoded->size.width) * 3,
                                         decoded->pixels});
    if (!raster) {
      return std::unexpected(SourceError::WOULD_BLOCK);
    }
    return std::move(*raster);
  } catch (const std::bad_alloc &) {
    return std::unexpected(SourceError::NO_MEMORY);
  } catch (const ImageBudgetError &error) {
    return std::unexpected(error.cause);
  } catch (const ReaderError &error) {
    if (stop.stop_requested()) {
      return std::unexpected(SourceError::CANCELLED);
    }
    if (error.code != ErrorCode::INVALID_IMAGE) {
      return std::unexpected(error.code == ErrorCode::LIMIT_EXCEEDED ? SourceError::PAGE_TOO_LARGE
                                                                     : SourceError::IO_ERROR);
    }
  }
  constexpr RasterExtent PLACEHOLDER{12, 8};
  auto pixels = state.raster->makeBuffer(PLACEHOLDER);
  if (!pixels) {
    return std::unexpected(SourceError::WOULD_BLOCK);
  }
  for (int y = 0; y < PLACEHOLDER.height; ++y) {
    for (int x = 0; x < PLACEHOLDER.width; ++x) {
      const bool cross = x * PLACEHOLDER.height / PLACEHOLDER.width == y ||
                         (PLACEHOLDER.width - 1 - x) * PLACEHOLDER.height / PLACEHOLDER.width == y;
      const auto offset = (static_cast<std::size_t>(y) * PLACEHOLDER.width + x) * 3;
      pixels->pixels()[offset] = cross ? 191 : 59;
      pixels->pixels()[offset + 1] = cross ? 97 : 66;
      pixels->pixels()[offset + 2] = cross ? 106 : 82;
    }
  }
  if (stop.stop_requested()) {
    return std::unexpected(SourceError::CANCELLED);
  }
  auto placeholder = std::move(*pixels).seal();
  if (!placeholder) {
    return std::unexpected(SourceError::CLOSED);
  }
  state.unavailableImages.store(true);
  return std::move(*placeholder);
}

std::expected<std::size_t, SourceError>
styleCodeFragment(const State &state, const Paragraph *paragraph, const Span *piece, std::size_t block,
                  std::size_t offset, std::string_view bytes, std::size_t inPiece, std::size_t &count, bool selected,
                  const ThemePalette &palette, std::span<MixedTextSpan> styles, std::stop_token stop) {
  const bool deferredCode =
    state.code && paragraph && piece && paragraph->codeProfile && paragraph->syntaxLanguage.empty();
  if (deferredCode) {
    count = std::min(count, CODE_WINDOW_BYTES);
    // Avoid ending a local UTF-8 preview inside a scalar. A smaller source
    // protocol fragment remains readable even when no complete scalar fits.
    auto boundary = count;
    while (boundary && inPiece + boundary < bytes.size() &&
           (static_cast<unsigned char>(bytes[inPiece + boundary]) & 0xc0) == 0x80)
      --boundary;
    if (boundary)
      count = boundary;
  }
  styles[0] = {
    0, count, piece ? spanStyle(*paragraph, *piece, selected, palette, state.document->format) : paper(palette), {}};
  // A published complete finite annotation is already more precise than a
  // viewport-local preview; retain its existing spans without another job.
  if (!deferredCode)
    return 1;

  std::array<CodeSyntaxRun, CODE_RUNS> roles{};
  const auto projected = state.code->project(state.document, block, offset, bytes.substr(inPiece, count),
                                             std::span(roles).first(styles.size()), stop);
  if (!projected) {
    if (projected.error() == SourceError::CANCELLED)
      return std::unexpected(projected.error());
    return 1;
  }
  const auto &progress = projected->projection;
  if (!progress.produced || progress.produced > styles.size() || progress.nextSourceOffset <= offset ||
      progress.nextSourceOffset > offset + count)
    return 1;
  auto cursor = static_cast<std::uint64_t>(offset);
  for (const auto &role : std::span(roles).first(progress.produced)) {
    if (role.sourceOffset != cursor || !role.sourceLength || role.sourceLength > progress.nextSourceOffset - cursor)
      return 1;
    cursor += role.sourceLength;
  }
  if (cursor != progress.nextSourceOffset)
    return 1;

  count = static_cast<std::size_t>(progress.nextSourceOffset - offset);
  for (std::size_t index = 0; index < progress.produced; ++index) {
    const auto &role = roles[index];
    styles[index] = {
      static_cast<std::size_t>(role.sourceOffset - offset),
      static_cast<std::size_t>(role.sourceOffset - offset + role.sourceLength),
      spanStyle(*paragraph, *piece, selected, palette, state.document->format, codeAnnotationToken(role.role)),
      {}};
  }
  return progress.produced;
}

class BookProvider final : public MixedDocumentProvider {
public:
  explicit BookProvider(std::shared_ptr<State> state) : state_(std::move(state)) {
  }

  std::shared_ptr<SourceBudget> budget() const noexcept override {
    return state_->root;
  }

  bool hasGlobalOrigin() const noexcept override {
    return true;
  }

  bool remapsAnchors() const noexcept override {
    return true;
  }

  std::expected<MixedReadResult, SourceError> read(const MixedReadCommand &command, MixedSliceBuilder &out,
                                                   std::stop_token stop) override {
    auto presentation = state_->current.load();
    if (command.revision.source != state_->resource.identity ||
        command.revision.dataRevision != presentation->revision) {
      return std::unexpected(SourceError::REVISION_CHANGED);
    }
    std::size_t block{}, offset{};
    bool rawTable{};
    if (command.start.kind == SourceAnchorKind::CURSOR) {
      if (command.start.cursor.source != state_->resource.identity) {
        return std::unexpected(SourceError::INVALID_CURSOR);
      }
      rawTable = (command.start.cursor.token[0] & RAW_TABLE_CURSOR) != 0;
      block = static_cast<std::size_t>(command.start.cursor.token[0] & ~RAW_TABLE_CURSOR);
      offset = static_cast<std::size_t>(command.start.cursor.token[1]);
    } else if (command.start.kind != SourceAnchorKind::ENTRY) {
      return std::unexpected(SourceError::UNSUPPORTED);
    }
    if (block > state_->document->blocks.size() || (block == state_->document->blocks.size() && offset)) {
      return std::unexpected(SourceError::INVALID_CURSOR);
    }
    if (rawTable && (block == state_->document->blocks.size() ||
                     !std::holds_alternative<Paragraph>(state_->document->blocks[block]) ||
                     std::get<Paragraph>(state_->document->blocks[block]).tableCells.empty())) {
      return std::unexpected(SourceError::INVALID_CURSOR);
    }

    std::size_t fragments{}, copied{}, spans{};
    while (block < state_->document->blocks.size() && fragments < command.maxFragments) {
      if (stop.stop_requested()) {
        return std::unexpected(SourceError::CANCELLED);
      }
      const auto &value = state_->document->blocks[block];
      const RowId row{block + 1, 1};
      if (const auto *paragraph = std::get_if<Paragraph>(&value);
          paragraph && !paragraph->tableCells.empty() && !rawTable) {
        if (offset != 0) {
          return std::unexpected(SourceError::INVALID_CURSOR);
        }

        auto format = paragraphFormat(*state_->document, block, presentation->value,
                                      {state_->traits.get(), state_->document->blocks.size()});
        auto structure = paragraphStructure(*paragraph, state_->document->format);
        auto &table = structure.table.emplace();

        table.sourceBytes = paragraphBytes(*paragraph);
        table.totalColumns = paragraph->tableCells.size();
        table.firstColumn = std::min(presentation->value.tableFirstColumn, paragraph->tableCells.size() - 1);
        constexpr int MIN_TABLE_CELL_COLUMNS = 4;
        constexpr int TABLE_COLUMN_GAP = 2;
        const auto available = std::max(2, presentation->value.tableViewportColumns -
                                             static_cast<int>(paragraph->quoteDepth * 2 + paragraph->listIndent));
        const auto capacity = static_cast<std::size_t>(std::max<std::int64_t>(
          1, (static_cast<std::int64_t>(available) + TABLE_COLUMN_GAP) / (MIN_TABLE_CELL_COLUMNS + TABLE_COLUMN_GAP)));

        table.cellCount = static_cast<std::uint8_t>(
          std::min({MixedTableRow::MAX_VISIBLE_CELLS, capacity, paragraph->tableCells.size() - table.firstColumn}));
        table.header = paragraph->tableHeader;
        table.nextRowCursor = {state_->resource.identity, {block + 1, 0}};
        table.edgeAfter = block + 1 == state_->document->blocks.size() ? SourceEdge::FINAL_END : SourceEdge::MORE;

        for (std::size_t index = 0; index < table.cellCount; ++index) {
          const auto &cell = paragraph->tableCells[table.firstColumn + index];
          auto &target = table.cells[index];

          target.begin = cell.begin;
          target.end = cell.end;
          target.start = {state_->resource.identity, {RAW_TABLE_CURSOR | block, cell.begin}};
          target.preferredCells = cell.preferredCells;
          target.alignment = cell.alignment == Alignment::CENTER  ? MixedParagraphAlignment::CENTER
                             : cell.alignment == Alignment::RIGHT ? MixedParagraphAlignment::RIGHT
                                                                  : MixedParagraphAlignment::LEFT;
        }

        if (auto appended =
              out.structuredText(row, 0, {}, true, {}, paper(presentation->value.palette), format, &structure);
            !appended) {
          return std::unexpected(appended.error());
        }

        ++block;
        ++fragments;
        continue;
      }
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS || READER_ENABLE_NATIVE_CHEMISTRY
      if (!rawTable && std::holds_alternative<Paragraph>(value)) {
        const auto &paragraph = std::get<Paragraph>(value);
        if (fragments && state_->document->format == BookFormat::MARKDOWN && paragraph.preformatted &&
            (paragraph.codeLanguage == "math" || paragraph.codeLanguage == "mermaid" ||
             paragraph.codeLanguage == "plot" || paragraph.codeLanguage == "chemfig"))
          break;
        auto prepared = detail::prepareNativeGraphic(state_->nativeGraphics, paragraph, state_->document->format,
                                                     presentation->value, state_->root, stop);
        if (!prepared)
          return std::unexpected(prepared.error());
        if (state_->current.load()->revision != presentation->revision)
          return std::unexpected(SourceError::REVISION_CHANGED);
        if (*prepared) {
          if (offset)
            return std::unexpected(SourceError::INVALID_CURSOR);
          auto raster = detail::rasterNativeGraphic(**prepared, presentation->value, state_->raster, stop);
          if (!raster)
            return std::unexpected(raster.error());
          if (state_->current.load()->revision != presentation->revision)
            return std::unexpected(SourceError::REVISION_CHANGED);
          if (auto appended = out.image(row, std::move(*raster), presentation->value.palette.background); !appended)
            return std::unexpected(appended.error());
          ++block;
          ++fragments;
          break;
        }
      }
#endif
      if (const auto *image = std::get_if<ImageBlock>(&value); image && presentation->value.images) {
        // Let projection consume preceding text before admitting the next full image owner.
        if (fragments)
          break;

        if (offset) {
          return std::unexpected(SourceError::INVALID_CURSOR);
        }
        auto raster = documentImage(*state_, *image, stop);
        if (!raster) {
          return std::unexpected(raster.error());
        }
        if (auto append = out.image(row, std::move(*raster)); !append) {
          return std::unexpected(append.error());
        }
        ++block;
        ++fragments;
        // One image per source page keeps off-screen illustration decoding demand-driven.
        break;
      }
      const auto *paragraph = std::get_if<Paragraph>(&value);
      const auto *image = std::get_if<ImageBlock>(&value);
      const std::string_view alternative = image ? std::string_view(image->alternative) : std::string_view{};
      auto structure = paragraph ? paragraphStructure(*paragraph, state_->document->format) : MixedParagraphStructure{};
      const auto *metadata =
        paragraph && !rawTable && hasParagraphStructure(*paragraph, state_->document->format) ? &structure : nullptr;
      const auto length = paragraph ? paragraphBytes(*paragraph) : alternative.size();
      if (offset > length || (rawTable && offset == length)) {
        return std::unexpected(SourceError::INVALID_CURSOR);
      }
      if (offset == length) {
        auto append =
          out.structuredText(row, offset, {}, true, {}, paper(presentation->value.palette),
                             paragraph ? paragraphFormat(*state_->document, block, presentation->value,
                                                         {state_->traits.get(), state_->document->blocks.size()})
                                       : MixedParagraphFormat{},
                             metadata);
        if (!append) {
          return std::unexpected(append.error());
        }
        ++block;
        offset = 0;
        ++fragments;
        continue;
      }
      if (copied == command.maxTextBytes || spans == command.maxSpans) {
        break;
      }
      const Span *piece{};
      std::size_t pieceBegin{};
      std::string_view bytes = alternative;
      if (paragraph) {
        for (const auto &span : paragraph->spans) {
          if (offset < pieceBegin + span.text.size()) {
            piece = &span;
            bytes = span.text;
            break;
          }
          pieceBegin += span.text.size();
        }
      }
      if (paragraph && !piece) {
        return std::unexpected(SourceError::INVALID_CURSOR);
      }
      const auto inPiece = offset - pieceBegin;
      auto count = std::min(bytes.size() - inPiece, command.maxTextBytes - copied);
      bool selected{};
      if (auto selection = presentation->value.selection; selection && selection->block == block) {
        selected = offset >= selection->begin && offset < selection->end;
        if (offset < selection->begin) {
          count = std::min(count, selection->begin - offset);
        } else if (selected) {
          count = std::min(count, selection->end - offset);
        }
      }
      std::array<MixedTextSpan, CODE_RUNS> styles{};
      const auto capacity = std::min(CODE_RUNS, command.maxSpans - spans);
      auto styleCount = styleCodeFragment(*state_, paragraph, piece, block, offset, bytes, inPiece, count, selected,
                                          presentation->value.palette, std::span(styles).first(capacity), stop);
      if (!styleCount)
        return std::unexpected(styleCount.error());
      if (piece && !piece->link.empty()) {
        if (const auto found = state_->document->anchors.find(piece->link); found != state_->document->anchors.end()) {
          auto link = blockAnchor(*state_, *presentation, found->second, 0);
          if (link)
            for (auto &style : std::span(styles).first(*styleCount))
              style.link = *link;
        }
      }
      auto append = out.structuredText(
        row, offset, bytes.substr(inPiece, count), offset + count == length,
        std::span<const MixedTextSpan>(styles).first(*styleCount), paper(presentation->value.palette),
        paragraph ? paragraphFormat(*state_->document, block, presentation->value,
                                    {state_->traits.get(), state_->document->blocks.size()})
                  : MixedParagraphFormat{},
        metadata);
      if (!append) {
        return std::unexpected(append.error());
      }
      offset += count;
      copied += count;
      spans += *styleCount;
      ++fragments;
      if (rawTable) {
        if (offset == length) {
          ++block;
          offset = 0;
          rawTable = false;
        }

        break;
      }
      if (offset == length) {
        ++block;
        offset = 0;
      }
    }
    if (state_->current.load()->revision != presentation->revision) {
      return std::unexpected(SourceError::REVISION_CHANGED);
    }
    return MixedReadResult{{state_->resource.identity, {rawTable ? RAW_TABLE_CURSOR | block : block, offset}},
                           block == state_->document->blocks.size() ? SourceEdge::FINAL_END : SourceEdge::MORE};
  }

  std::expected<MixedAnchorResolution, SourceError> resolve(const MixedAnchor &anchor, std::uint64_t revision,
                                                            std::stop_token stop) override {
    auto presentation = state_->current.load();
    if (anchor.resource != state_->resource || revision != presentation->revision || !anchor.revision ||
        anchor.revision > revision) {
      return std::unexpected(SourceError::REVISION_CHANGED);
    }
    const auto row = std::visit(
      [](const auto &position) {
        return position.block;
      },
      anchor.position);
    if (!row.value || row.generation != 1 || row.value > state_->document->blocks.size()) {
      return std::unexpected(SourceError::ROW_NOT_FOUND);
    }
    const auto block = static_cast<std::size_t>(row.value - 1);
    auto result = blockAnchor(*state_, *presentation, block, 0);
    if (!result)
      return std::unexpected(result.error());
    bool generatedImage = false;
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS || READER_ENABLE_NATIVE_CHEMISTRY
    if (const auto *paragraph = std::get_if<Paragraph>(&state_->document->blocks[block])) {
      auto prepared = detail::prepareNativeGraphic(state_->nativeGraphics, *paragraph, state_->document->format,
                                                   presentation->value, state_->root, stop);
      if (!prepared)
        return std::unexpected(prepared.error());
      generatedImage = prepared->has_value();
      if (state_->current.load()->revision != presentation->revision)
        return std::unexpected(SourceError::REVISION_CHANGED);
    }
#endif
    if (generatedImage) {
      if (const auto *oldImage = std::get_if<MixedImagePosition>(&anchor.position))
        result->position = *oldImage;
      else {
        const auto offset = std::get<MixedTextPosition>(anchor.position).byteOffset;
        const auto &paragraph = std::get<Paragraph>(state_->document->blocks[block]);
        const auto length = paragraphBytes(paragraph);
        // Preserve the semantic end boundary; interior bytes map to the image start.
        const auto fraction = length && offset == length ? MixedImagePosition::IMAGE_END : 0;
        result->position = MixedImagePosition{row, fraction};
      }
    } else if (result->position.index() == anchor.position.index()) {
      result->position = anchor.position;
    } else if (std::holds_alternative<Paragraph>(state_->document->blocks[block]) &&
               std::holds_alternative<MixedImagePosition>(anchor.position)) {
      result->position = MixedTextPosition{row, 0};
    } else {
      return std::unexpected(SourceError::ROW_NOT_FOUND);
    }
    if (const auto *position = std::get_if<MixedTextPosition>(&anchor.position)) {
      if (const auto *paragraph = std::get_if<Paragraph>(&state_->document->blocks[block])) {
        auto checked = boundary(*state_, paragraph, {}, position->byteOffset, false, stop);
        if (!checked) {
          return std::unexpected(checked.error());
        }
      } else {
        auto checked = boundary(*state_, nullptr, std::get<ImageBlock>(state_->document->blocks[block]).alternative,
                                position->byteOffset, false, stop);
        if (!checked) {
          return std::unexpected(checked.error());
        }
      }
    }
    if (stop.stop_requested()) {
      return std::unexpected(SourceError::CANCELLED);
    }
    const auto lastIndex = state_->document->blocks.size() - 1;
    if ((block != lastIndex && mayRenderNativeBlock(*state_, *presentation, lastIndex)) ||
        (block && mayRenderNativeBlock(*state_, *presentation, block - 1))) {
      return MixedAnchorResolution{*result, {state_->resource.identity, {block, 0}}, std::nullopt};
    }
    auto last = blockAnchor(*state_, *presentation, state_->document->blocks.size() - 1, 0);
    if (!last) {
      return std::unexpected(last.error());
    }
    // The context's last hint must use the resolved visual kind for the same block.
    if (block + 1 == state_->document->blocks.size()) {
      if (std::holds_alternative<MixedImagePosition>(result->position))
        last->position = MixedImagePosition{row, 0};
      else
        last->position = MixedTextPosition{row, 0};
    }
    MixedBlockContext context{std::nullopt, *last};
    if (block) {
      auto previous = blockAnchor(*state_, *presentation, block - 1, 0);
      if (!previous) {
        return std::unexpected(previous.error());
      }
      context.previousBlockStart = *previous;
    }
    return MixedAnchorResolution{*result, {state_->resource.identity, {block, 0}}, context};
  }

private:
  std::shared_ptr<State> state_;
};
} // namespace

PortalsDocument::PortalsDocument(std::shared_ptr<State> state, std::shared_ptr<MixedDocumentSource> source,
                                 std::shared_ptr<detail::PortalsCodeOwner> codeOwner)
    : state_(std::move(state)), source_(std::move(source)), codeOwner_(std::move(codeOwner)) {
}

std::expected<PortalsDocument, SourceError> PortalsDocument::create(std::unique_ptr<Document> document,
                                                                    std::shared_ptr<SourceBudget> budget,
                                                                    std::shared_ptr<RasterContext> raster,
                                                                    Limits limits) {
  if (!document || !budget || !raster || !raster->domainId() || !limits.maxTextParagraphBytes ||
      document->blocks.size() > limits.maxBlocks) {
    return std::unexpected(SourceError::INVALID_ARGUMENT);
  }
  try {
    const auto bytes = retainedBytes(*document);
    if (!bytes) {
      return std::unexpected(SourceError::PAGE_TOO_LARGE);
    }
    auto documentCredit = budget->reserve({*bytes});
    if (!documentCredit) {
      return std::unexpected(documentCredit.error());
    }
    DocumentOwner admitted{std::move(*documentCredit), std::move(document)};
    std::size_t linkCount{};

    for (auto &block : admitted.document->blocks) {
      if (auto *paragraph = std::get_if<Paragraph>(&block)) {
        if (paragraphBytes(*paragraph) > limits.maxTextParagraphBytes) {
          return std::unexpected(SourceError::PAGE_TOO_LARGE);
        }
        if (paragraph->quoteDepth > MixedParagraphStructure::MAX_QUOTE_DEPTH ||
            paragraph->quoteIndents.size() != paragraph->quoteDepth ||
            !std::ranges::is_sorted(paragraph->quoteIndents) ||
            (!paragraph->quoteIndents.empty() && paragraph->quoteIndents.back() > paragraph->listIndent) ||
            paragraph->listIndent >
              static_cast<unsigned>(std::numeric_limits<int>::max()) - paragraph->quoteDepth * 2 ||
            paragraph->listMarker.size() > paragraph->listIndent ||
            (!paragraph->listMarker.empty() &&
             static_cast<std::uint64_t>(paragraph->listMarkerOffset) + paragraph->listMarker.size() >
               static_cast<std::uint64_t>(paragraph->listIndent) + paragraph->quoteDepth * 2) ||
            paragraph->listMarker.size() > 32 || !std::ranges::all_of(paragraph->listMarker, [](unsigned char ch) {
              return ch >= 0x20 && ch < 0x7f;
            })) {
          return std::unexpected(SourceError::INVALID_REPLY);
        }
        for (std::size_t index = 0; index < paragraph->spans.size(); ++index) {
          auto &span = paragraph->spans[index];

          if (!canonicalize(span.text, paragraph->preformatted)) {
            return std::unexpected(SourceError::INVALID_REPLY);
          }

          if (beginsLink(*paragraph, index) && !addBytes(linkCount, 1)) {
            return std::unexpected(SourceError::PAGE_TOO_LARGE);
          }
        }
        const auto length = paragraphBytes(*paragraph);
        std::size_t end{};
        std::size_t boundarySpan{};
        std::size_t boundarySpanBegin{};
        // Cell endpoints are ordered. Walk canonical owning spans only once;
        // table semantics may split graphemes, but never a UTF-8 scalar.
        const auto scalarBoundary = [&](std::size_t offset) {
          while (boundarySpan < paragraph->spans.size()) {
            const auto &text = paragraph->spans[boundarySpan].text;

            if (offset - boundarySpanBegin < text.size()) {
              return (static_cast<unsigned char>(text[offset - boundarySpanBegin]) & 0xC0) != 0x80;
            }

            boundarySpanBegin += text.size();
            ++boundarySpan;
          }

          return offset == length;
        };

        for (const auto &cell : paragraph->tableCells) {
          if (cell.begin < end || cell.end < cell.begin || cell.end > length || cell.alignment < Alignment::LEFT ||
              cell.alignment > Alignment::JUSTIFY || !cell.preferredCells || !scalarBoundary(cell.begin) ||
              !scalarBoundary(cell.end)) {
            return std::unexpected(SourceError::INVALID_REPLY);
          }

          end = cell.end;
        }
      } else {
        auto &alternative = std::get<ImageBlock>(block).alternative;
        if (alternative.size() > limits.maxTextParagraphBytes) {
          return std::unexpected(SourceError::PAGE_TOO_LARGE);
        }
        if (!canonicalize(alternative, false)) {
          return std::unexpected(SourceError::INVALID_REPLY);
        }
      }
    }

    SourceCredit traitsCredit;
    std::unique_ptr<BookParagraphTraits[]> traits;
    const auto blockCount = admitted.document->blocks.size();

    if (blockCount) {
      std::size_t traitsBytes{};
      if (!addBytes(traitsBytes, blockCount, sizeof(BookParagraphTraits))) {
        return std::unexpected(SourceError::PAGE_TOO_LARGE);
      }
      auto admission = budget->reserve({traitsBytes});
      if (!admission) {
        return std::unexpected(admission.error());
      }
      traitsCredit = std::move(*admission);
      traits = std::make_unique<BookParagraphTraits[]>(blockCount);
      for (std::size_t block = 0; block < blockCount; ++block) {
        traits[block] = bookParagraphTraits(admitted.document->blocks[block]);
      }
    }

    SourceCredit linkCredit;
    std::unique_ptr<LinkEntry[]> links;

    if (linkCount) {
      std::size_t indexBytes = LINK_INDEX_OWNER_ALLOWANCE;

      if (!addBytes(indexBytes, linkCount, sizeof(LinkEntry))) {
        return std::unexpected(SourceError::PAGE_TOO_LARGE);
      }

      auto admission = budget->reserve({indexBytes});

      if (!admission) {
        return std::unexpected(admission.error());
      }

      linkCredit = std::move(*admission);
      links = std::make_unique<LinkEntry[]>(linkCount);

      std::size_t entry{};

      for (std::size_t block = 0; block < admitted.document->blocks.size(); ++block) {
        const auto *paragraph = std::get_if<Paragraph>(&admitted.document->blocks[block]);

        if (!paragraph) {
          continue;
        }

        for (std::size_t first = 0; first < paragraph->spans.size();) {
          if (!beginsLink(*paragraph, first)) {
            ++first;

            continue;
          }

          auto end = first + 1;

          while (end < paragraph->spans.size() && paragraph->spans[end].link == paragraph->spans[first].link) {
            ++end;
          }

          links[entry++] = {block, first, end - first};
          first = end;
        }
      }
    }

    auto owner = std::make_shared<DocumentOwner>(std::move(admitted));
    std::shared_ptr<const Document> book(owner, owner->document.get());
    auto stateCredit = budget->reserve({std::max(OWNER_ALLOWANCE, sizeof(State))});
    if (!stateCredit) {
      return std::unexpected(stateCredit.error());
    }
    auto presentationCredit = budget->reserve({std::max(OWNER_ALLOWANCE, sizeof(PresentationOwner))});
    if (!presentationCredit) {
      return std::unexpected(presentationCredit.error());
    }
    auto presentation =
      std::make_shared<PresentationOwner>(std::move(*presentationCredit), PortalsDocumentPresentation{}, 1);
    auto state = std::make_shared<State>();
    state->credit = std::move(*stateCredit);
    state->linkCredit = std::move(linkCredit);
    state->traitsCredit = std::move(traitsCredit);
    state->links = std::move(links);
    state->traits = std::move(traits);
    state->linkCount = linkCount;
    state->root = budget;
    state->document = std::move(book);
    state->raster = std::move(raster);
    state->images = std::make_unique<ImageStore>(state->document, limits, budget);
    state->current.store(std::move(presentation));
    state->limits = limits;
    state->codeEnabled = std::ranges::any_of(state->document->blocks, [](const Block &block) {
      const auto *paragraph = std::get_if<Paragraph>(&block);
      return paragraph && paragraph->codeProfile;
    });
    const bool needsCodeRefinement = std::ranges::any_of(state->document->blocks, [](const Block &block) {
      const auto *paragraph = std::get_if<Paragraph>(&block);
      return paragraph && paragraph->codeProfile && paragraph->syntaxLanguage.empty();
    });
    if (needsCodeRefinement) {
      auto code = detail::CodeGroupSyntaxCache::create(budget);
      if (code)
        state->code = std::move(*code);
      else
        state->codeAdmissionError = code.error();
    }
    std::shared_ptr<detail::PortalsCodeOwner> codeOwner;
    if (state->code) {
      auto credit = budget->reserve({OWNER_ALLOWANCE});
      if (credit) {
        try {
          codeOwner = std::make_shared<detail::PortalsCodeOwner>();
          codeOwner->credit = std::move(*credit);
          codeOwner->code = state->code;
        } catch (const std::bad_alloc &) {
          state->codeAdmissionError = SourceError::NO_MEMORY;
        }
      } else
        state->codeAdmissionError = credit.error();
      if (!codeOwner) {
        state->code->cancel();
        state->code.reset();
      }
    }
    auto provider = std::make_shared<BookProvider>(state);
    auto source = MixedDocumentSource::create(std::move(provider), budget);
    if (!source) {
      return std::unexpected(source.error());
    }
    state->resource = (*source)->resource();
    return PortalsDocument(std::move(state), std::move(*source), std::move(codeOwner));
  } catch (const std::bad_alloc &) {
    return std::unexpected(SourceError::NO_MEMORY);
  }
}

std::shared_ptr<const Document> PortalsDocument::document() const noexcept {
  return state_->document;
}

std::size_t PortalsDocument::linkCount() const noexcept {
  return state_ ? state_->linkCount : 0;
}

std::optional<PortalsDocumentLink> PortalsDocument::linkAt(std::size_t index) const noexcept {
  if (!state_ || index >= state_->linkCount) {
    return {};
  }

  const auto &entry = state_->links[index];
  const auto &paragraph = std::get<Paragraph>(state_->document->blocks[entry.block]);
  const auto spans = std::span<const Span>(paragraph.spans).subspan(entry.firstSpan, entry.spanCount);

  return PortalsDocumentLink{entry.block, spans, spans.front().link};
}

std::shared_ptr<MixedDocumentSource> PortalsDocument::source() const noexcept {
  return source_;
}

std::uint64_t PortalsDocument::revision() const noexcept {
  return state_->current.load()->revision;
}

PortalsDocumentPresentation PortalsDocument::presentation() const noexcept {
  return state_->current.load()->value;
}

bool PortalsDocument::hasUnavailableImages() const noexcept {
  return state_->unavailableImages.load();
}

std::expected<bool, SourceError> PortalsDocument::serviceCode(BackgroundExecutor &executor) noexcept {
  if (std::this_thread::get_id() != state_->owner)
    return std::unexpected(SourceError::WRONG_THREAD);
  if (!state_->code)
    return false;
  state_->code->service(executor);
  const auto epoch = state_->code->epoch();
  return std::exchange(state_->servicedCodeEpoch, epoch) != epoch;
}

std::uint64_t PortalsDocument::codeEpoch() const noexcept {
  return state_->code ? state_->code->epoch() : 0;
}

PortalsCodeStatus PortalsDocument::codeStatus() const noexcept {
  const auto status = state_->code ? state_->code->status() : detail::CodeGroupSyntaxStatus{};
  return {state_->codeEnabled, status.refining,
          status.failure ? std::optional(status.failure->source.code) : state_->codeAdmissionError};
}

std::expected<void, SourceError> PortalsDocument::cancelCode() noexcept {
  if (std::this_thread::get_id() != state_->owner)
    return std::unexpected(SourceError::WRONG_THREAD);
  if (state_->code)
    state_->code->cancel();
  return {};
}

std::expected<std::uint64_t, SourceError> PortalsDocument::setPresentation(PortalsDocumentPresentation value) {
  if (value.alignment < Alignment::LEFT || value.alignment > Alignment::JUSTIFY || value.tableViewportColumns <= 0 ||
      value.graphicViewportWidth < 0 || value.graphicFontHeight < 0 || !validGraphicFont(value.formulaFont) ||
      !validGraphicFont(value.labelFont) ||
      (value.selection &&
       (value.selection->block >= state_->document->blocks.size() || value.selection->begin >= value.selection->end))) {
    return std::unexpected(SourceError::INVALID_ARGUMENT);
  }
  if (state_->owner != std::this_thread::get_id()) {
    return std::unexpected(SourceError::WRONG_THREAD);
  }
  auto current = state_->current.load();
  if (current->value == value) {
    return current->revision;
  }
  if (current->revision == std::numeric_limits<std::uint64_t>::max()) {
    return std::unexpected(SourceError::IDENTITY_EXHAUSTED);
  }
  auto credit = state_->root->reserve({std::max(OWNER_ALLOWANCE, sizeof(PresentationOwner))});
  if (!credit) {
    return std::unexpected(credit.error());
  }
  try {
    auto next = std::make_shared<PresentationOwner>(std::move(*credit), value, current->revision + 1);
    state_->current.store(next);
    return next->revision;
  } catch (const std::bad_alloc &) {
    return std::unexpected(SourceError::NO_MEMORY);
  }
}

std::expected<MixedAnchor, SourceError> PortalsDocument::anchor(std::size_t block, std::uint64_t byteOffset) const {
  return blockAnchor(*state_, *state_->current.load(), block, byteOffset);
}

std::expected<MixedAnchor, SourceError> PortalsDocument::verifiedAnchor(std::size_t block, std::uint64_t byteOffset,
                                                                        std::stop_token stop) const {
  auto result = anchor(block, byteOffset);
  if (!result)
    return result;
  if (stop.stop_requested())
    return std::unexpected(SourceError::CANCELLED);
  if (std::holds_alternative<MixedImagePosition>(result->position)) {
    if (byteOffset)
      return std::unexpected(SourceError::INVALID_CURSOR);
    return result;
  }

  try {
    const auto *paragraph = std::get_if<Paragraph>(&state_->document->blocks[block]);
    const auto alternative = paragraph
                               ? std::string_view{}
                               : std::string_view(std::get<ImageBlock>(state_->document->blocks[block]).alternative);
    auto checked = boundary(*state_, paragraph, alternative, byteOffset, false, stop);
    if (!checked)
      return std::unexpected(checked.error());

    return result;
  } catch (const std::bad_alloc &) {
    return std::unexpected(SourceError::NO_MEMORY);
  }
}

std::expected<MixedAnchor, SourceError> PortalsDocument::target(std::string_view target) const {
  // Lookup avoids a temporary allocating key on the UI thread.
  for (const auto &[key, block] : state_->document->anchors) {
    if (key == target) {
      return anchor(block);
    }
  }
  return std::unexpected(SourceError::ROW_NOT_FOUND);
}

std::expected<MixedAnchor, SourceError> PortalsDocument::legacyAnchor(std::size_t block, double fraction,
                                                                      std::stop_token stop) const {
  if (!std::isfinite(fraction)) {
    return std::unexpected(SourceError::INVALID_ARGUMENT);
  }
  auto result = anchor(block);
  if (!result) {
    return result;
  }
  fraction = std::clamp(fraction, 0.0, 1.0);
  if (auto *image = std::get_if<MixedImagePosition>(&result->position)) {
    image->fraction = static_cast<std::uint32_t>(std::llround(fraction * MixedImagePosition::IMAGE_END));
  } else if (const auto *paragraph = std::get_if<Paragraph>(&state_->document->blocks[block])) {
    auto offset =
      boundary(*state_, paragraph, {}, static_cast<std::uint64_t>(fraction * paragraphBytes(*paragraph)), true, stop);
    if (!offset) {
      return std::unexpected(offset.error());
    }
    std::get<MixedTextPosition>(result->position).byteOffset = *offset;
  } else {
    const auto &alternative = std::get<ImageBlock>(state_->document->blocks[block]).alternative;
    auto offset =
      boundary(*state_, nullptr, alternative, static_cast<std::uint64_t>(fraction * alternative.size()), true, stop);
    if (!offset) {
      return std::unexpected(offset.error());
    }
    std::get<MixedTextPosition>(result->position).byteOffset = *offset;
  }
  return result;
}
} // namespace reader
