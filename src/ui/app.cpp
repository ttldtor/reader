// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../state_file.hpp"
#include "book_card_service.hpp"
#include "bookmarks_dialog.hpp"
#include "bounded_text_view.hpp"
#include "catalogue_frame.hpp"
#include "csv_table.hpp"
#include "document_clipboard.hpp"
#include "fixed_page_scroll.hpp"
#include "library_service.hpp"
#include "opds_service.hpp"
#include "reading_divider.hpp"
#include "search_source.hpp"
#include <random>
#include <sstream>

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <cstdlib>
#include <format>
#include <functional>
#include <limits>
#include <portals/background.hpp>
#include <portals/layout_snapshot.hpp>
#include <portals/ui.hpp>
#include <portals/ui_document_search.hpp>
#include <portals/ui_file_dialog.hpp>
#include <portals/ui_image_viewport.hpp>
#include <portals/ui_mixed_document.hpp>
#include <portals/ui_model_find.hpp>
#include <portals/ui_style.hpp>
#include <reader/app.hpp>
#include <reader/comic.hpp>
#include <reader/image.hpp>
#include <reader/page_layout.hpp>
#include <reader/page_view.hpp>
#include <reader/paged_book.hpp>
#include <reader/portals_document.hpp>
#include <reader/portals_page.hpp>
#include <reader/portals_terminal.hpp>
#include <reader/preferences.hpp>
#include <reader/recent.hpp>
#include <reader/source_text.hpp>
#include <reader/text_file.hpp>
#include <type_traits>
#include <utility>

namespace reader {
namespace {
using namespace portals;
// Source-provider builds require the same paged chooser API as installed packages.
static_assert(requires(FileDialogBrowser &browser, const FileDialogPageRequest &page) {
  browser.requestPage(std::filesystem::path{}, page);
});
constexpr MixedDocumentViewConfig DOCUMENT_VIEW{.imageMaxWidth = 1280, .imageUpscale = false, .imageCentered = true};
constexpr std::size_t LINK_LABEL_PREVIEW_BYTES = 240;
constexpr std::size_t LINK_LABEL_PREVIEW_RUNS = 64;
constexpr std::size_t LINK_ADDRESS_FIELD_BYTES = 128 * 1024;
// Batch bounded projection quanta without UI round trips during page navigation.
constexpr auto READING_VIEW = [] {
  auto config = DOCUMENT_VIEW;

  config.workerQuanta = 16;

  return config;
}();
constexpr int BOOK_CARD_MAX_TEXT_COLUMNS = 80;
constexpr int BOOK_CARD_MIN_COVER_COLUMNS = 16;
constexpr int BOOK_CARD_MAX_COVER_COLUMNS = 36;
constexpr int BOOK_CARD_COVER_COLUMN_DIVISOR = 3;
// Reading/search and both card views may retain old sources while replacements are admitted.
constexpr std::size_t READER_SOURCE_CONSUMERS = 16;
// One long syntax pass leaves one worker available for interactive view preparation.
constexpr std::size_t READER_BACKGROUND_WORKERS = 2;
// MixedDocumentView reserves one widget column for its keyboard-focus gutter.
constexpr int DOCUMENT_FOCUS_GUTTER = 1;
// Native block text follows the negotiated terminal font scale, in raster pixels.
constexpr int GRAPHIC_FONT_CELL_NUMERATOR = 3;
constexpr int GRAPHIC_FONT_CELL_DENOMINATOR = 2;
constexpr int GRAPHIC_MIN_FONT_HEIGHT = 12;
constexpr int GRAPHIC_MAX_FONT_HEIGHT = 64;
constexpr int PAGE_OVERLAP = 2;
constexpr int MAX_PENDING_TEXT_PAGES = 32;
constexpr int TEXT_WHEEL_LINES = 3;
constexpr unsigned MAX_CONTENTS_DEPTH = 12;
constexpr std::size_t COMMAND_CAPTION_COLUMNS = 14;
constexpr std::size_t MAX_HISTORY = 128;
constexpr SizePolicy SETTINGS_VIEWPORT_POLICY{.width = {.preferred = 38, .maximum = 38},
                                              .height = {.preferred = 10, .maximum = 10}};

/** @brief Presentation of a delimited file; both views retain bounded source access. */
enum class DelimitedView {
  TABLE, ///< Finite parsed record window with column and cell navigation.
  TEXT   ///< Literal source text, including authored quotes and delimiters.
};

/** @brief Find an authored Markdown position near a rendered block.
 * @param document Parsed Markdown containing original byte marks when supported.
 * @param block Current logical block, including images and synthetic paragraphs.
 * @return Preceding authored mark, otherwise the first following mark, or zero.
 */
std::uint64_t markdownSourceOffset(const Document &document, std::size_t block) noexcept {
  const auto end = std::min(block + (block < document.blocks.size()), document.blocks.size());
  for (auto index = end; index > 0; --index)
    if (const auto *paragraph = std::get_if<Paragraph>(&document.blocks[index - 1]);
        paragraph && paragraph->sourceByteOffset)
      return *paragraph->sourceByteOffset;

  for (auto index = end; index < document.blocks.size(); ++index)
    if (const auto *paragraph = std::get_if<Paragraph>(&document.blocks[index]);
        paragraph && paragraph->sourceByteOffset)
      return *paragraph->sourceByteOffset;

  return 0;
}

std::string_view librarySortName(LibrarySort sort) {
  switch (sort) {
  case LibrarySort::TITLE:
    return "Title";
  case LibrarySort::AUTHOR:
    return "Author";
  case LibrarySort::FORMAT:
    return "Format";
  case LibrarySort::RECENT:
    return "Added";
  }

  return "Title";
}

constexpr int documentViewportColumns(int textColumns, std::uint8_t columns = 1) {
  const auto count = columns == 2 ? 2 : 1;
  const auto gap = count == 2 ? READING_VIEW.columnGapCells : 0;
  const auto maximum = (std::numeric_limits<int>::max() - DOCUMENT_FOCUS_GUTTER - gap) / count;

  return std::min(textColumns, maximum) * count + gap + DOCUMENT_FOCUS_GUTTER;
}

MixedDocumentViewConfig readingViewConfig(PageLayout layout, bool showFocusMarker = false) {
  auto config = READING_VIEW;

  config.columnCount = layout == PageLayout::TWO_PAGES ? 2 : 1;
  config.showFocusMarker = showFocusMarker;

  return config;
}

std::optional<std::size_t> tableColumnAt(const Document &document, std::size_t block, std::uint64_t offset) {
  if (block >= document.blocks.size()) {
    return {};
  }

  const auto *paragraph = std::get_if<Paragraph>(&document.blocks[block]);

  if (!paragraph || paragraph->tableCells.empty()) {
    return {};
  }

  const auto &cells = paragraph->tableCells;
  const auto cell =
    std::lower_bound(cells.begin(), cells.end(), offset, [](const TableCell &value, std::uint64_t position) {
      return value.end < position;
    });

  if (cell == cells.end()) {
    return cells.size() - 1;
  }

  const auto index = static_cast<std::size_t>(cell - cells.begin());

  return offset < cell->begin && index ? index - 1 : index;
}

std::string pathText(const std::filesystem::path &path) {
  const auto bytes = path.u8string();

  return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

std::filesystem::path textPath(std::string_view text) {
  constexpr std::string_view WHITESPACE = " \t\r\n";

  const auto first = text.find_first_not_of(WHITESPACE);

  if (first == std::string_view::npos) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Enter a book path.");
  }

  text = text.substr(first, text.find_last_not_of(WHITESPACE) - first + 1);

  if (text.size() >= 2 &&
      ((text.front() == '"' && text.back() == '"') || (text.front() == '\'' && text.back() == '\''))) {
    text = text.substr(1, text.size() - 2);
  }

  if (text.empty()) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Enter a book path.");
  }

  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t *>(text.data()), text.size()));
}

CellRect rect(CellPoint origin, CellSize size) {
  auto value = CellRect::from(origin, size);

  if (!value)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Reader geometry overflow.");

  return *value;
}

CellStyle paperStyle(const ThemePalette &palette) {
  return {.foreground = palette.foreground, .background = palette.background};
}

CellStyle navigationSelectionStyle(const ThemePalette &palette) {
  return {.foreground = palette.foreground, .background = palette.selection, .bold = true};
}

StyleSheet readerStyleSheet(const ThemePalette &palette) {
  constexpr CellPoint DIALOG_SHADOW_OFFSET{2, 1};
  constexpr std::uint8_t DIALOG_SHADOW_OPACITY = 35;
  auto sheet = themeFromTokens(readerThemeTokens(palette));
  StyleRule dialogPanel;

  dialogPanel.selector.classes = {"dialog-panel"};
  dialogPanel.declarations.frameTitle = {
    .foreground = palette.foreground, .background = palette.background, .bold = true};
  dialogPanel.declarations.frameEnds = {.foreground = palette.accent, .background = palette.background, .bold = false};
  // Shade the book outside the opaque panel; geometry and input remain unchanged.
  dialogPanel.declarations.shadow.mode = ShadowMode::OVERLAY;
  dialogPanel.declarations.shadow.offsetX = DIALOG_SHADOW_OFFSET.x;
  dialogPanel.declarations.shadow.offsetY = DIALOG_SHADOW_OFFSET.y;
  dialogPanel.declarations.shadow.color = RgbColor{0, 0, 0};
  dialogPanel.declarations.shadow.opacity = DIALOG_SHADOW_OPACITY;
  sheet.rules.push_back(std::move(dialogPanel));

  StyleRule status;

  status.selector.type = "Label";
  status.selector.classes = {"reader-status"};
  status.declarations.foreground = palette.foreground;
  status.declarations.background = palette.selection;
  sheet.rules.push_back(std::move(status));

  StyleRule errorSurface;

  errorSurface.selector.classes = {"reader-opds-error-surface"};
  errorSurface.selector.state = StyleState::NORMAL;
  errorSurface.declarations.foreground = palette.foreground;
  errorSurface.declarations.background = palette.codeSurface;
  sheet.rules.push_back(std::move(errorSurface));

  const auto errorColor = palette.codeColors[static_cast<std::size_t>(CodeToken::ERROR)];

  for (const auto *name : {"reader-opds-error-frame", "reader-opds-error-title"}) {
    StyleRule emphasis;

    emphasis.selector.classes = {"reader-opds-error-surface", name};
    emphasis.selector.state = StyleState::ANY;
    emphasis.declarations.foreground = errorColor;
    emphasis.declarations.background = palette.codeSurface;
    emphasis.declarations.bold = std::string_view(name) == "reader-opds-error-title";

    if (std::string_view(name) == "reader-opds-error-frame") {
      // Focus-within styles have explicit frame parts; overriding only the common
      // colors would let a focused Retry replace the diagnostic's perimeter.
      const StylePaintDeclarations stroke{.foreground = errorColor, .background = palette.codeSurface, .bold = false};

      emphasis.declarations.frameLine = stroke;
      emphasis.declarations.frameTitle = stroke;
      emphasis.declarations.frameEnds = stroke;
    }
    sheet.rules.push_back(std::move(emphasis));
  }

  return sheet;
}

/** @brief Read the host's configured home path without filesystem access.
 * @return An absolute native user-home path, or empty when no usable value is configured.
 */
std::filesystem::path readerHomeDirectory() {
#ifdef _WIN32
  std::size_t count{};

  if (_wgetenv_s(&count, nullptr, 0, L"USERPROFILE") || count <= 1)
    return {};

  std::wstring home(count, L'\0');

  if (_wgetenv_s(&count, home.data(), home.size(), L"USERPROFILE") || count <= 1)
    return {};

  home.resize(count - 1);
#else
  const auto *configured = std::getenv("HOME");

  if (!configured || !*configured)
    return {};

  std::string home(configured);
#endif
  std::filesystem::path result(home);

  return result.is_absolute() ? result : std::filesystem::path{};
}

ThemeMode nextThemeMode(ThemeMode mode) noexcept {
  switch (mode) {
  case ThemeMode::AUTO:
    return ThemeMode::LIGHT;
  case ThemeMode::LIGHT:
    return ThemeMode::PAPER;
  case ThemeMode::PAPER:
    return ThemeMode::DARK;
  case ThemeMode::DARK:
    return ThemeMode::MIDNIGHT;
  case ThemeMode::MIDNIGHT:
    return ThemeMode::AUTO;
  }

  return ThemeMode::AUTO;
}

std::string_view alignmentName(Alignment value) {
  switch (value) {
  case Alignment::LEFT:
    return "left";
  case Alignment::CENTER:
    return "center";
  case Alignment::RIGHT:
    return "right";
  case Alignment::JUSTIFY:
    return "justify";
  }

  return "left";
}

// Escaping page-provider aliases keep the auxiliary ledger and its root allowance alive together.
struct DecodedBudgetOwner {
  SourceCredit metadata;
  std::shared_ptr<SourceBudget> budget;
};

struct ManagedBookPosition {
  std::string catalogue;
  LibraryBook book;
};

struct LibraryOpenRequest {
  std::uint64_t ticket{};
  std::filesystem::path path;
  std::optional<TextEncoding> encoding;
  std::optional<DelimitedView> view;
};

struct RelinkSelection {
  LibraryBook book;
  std::filesystem::path previous;
};

struct BookFileVersion {
  std::uintmax_t size{};
  std::int64_t modified{};
  bool operator==(const BookFileVersion &) const = default;
};

std::optional<BookFileVersion> bookFileVersion(const std::filesystem::path &path) {
  std::error_code error;

  if (path.empty() || !std::filesystem::is_regular_file(path, error) || error)
    return {};
  const auto size = std::filesystem::file_size(path, error);
  const auto modified = error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(path, error);

  if (error)
    return {};

  return BookFileVersion{size, static_cast<std::int64_t>(modified.time_since_epoch().count())};
}

std::optional<BookFileVersion> bookmarkFileVersion(const std::filesystem::path &path) {
  if (auto regular = bookFileVersion(path))
    return regular;

  std::error_code error;

  if (path.empty() || !std::filesystem::is_directory(path, error) || error)
    return {};

  const auto modified = std::filesystem::last_write_time(path, error);

  return error ? std::nullopt : std::optional(BookFileVersion{0, modified.time_since_epoch().count()});
}

// A display excerpt must never assemble a complete large source paragraph.
std::string bookmarkTextPrefix(std::string_view text, std::size_t limit) {
  auto bytes = std::min(text.size(), limit);

  while (bytes && bytes < text.size() && (static_cast<unsigned char>(text[bytes]) & 0xc0) == 0x80)
    --bytes;

  return sanitizeText(text.substr(0, bytes));
}

struct BookOpenPolicy {
  bool restoringMarkdownSource{};
  bool recordRecent{true};
  std::optional<BookFileVersion> expectedVersion;
  std::optional<ReadingPosition> namedPosition;
  std::optional<TextMode> textMode;
};

/** @brief Owning inspector intent retained while a resized scene is replaced. */
struct DocumentInfoRequest {
  std::string title;            ///< Unprefixed metadata title, never a borrowed widget label.
  std::filesystem::path source; ///< Absolute selected source; may differ from the currently read book.
  bool pathFocused{};           ///< Restore the readonly path field rather than the filename field.
};

struct NamedBookmarkRequest {
  std::uint64_t ticket{}, generation{};
  bool add{};
  BookmarkBook book;
  Bookmark mark;
};

struct BookFileMutation {
  LibraryBook book;
  std::filesystem::path previous, destination;
  bool rename{};
};

struct SuspendedBook {
  std::uint64_t emptyGeneration{};
  TextEncoding encoding{TextEncoding::AUTO};
  DelimitedView view{DelimitedView::TABLE};
  BookFormat format{BookFormat::TEXT};
  BookFileVersion version;
  std::optional<ReadingPosition> markdownReturn;
  std::uint64_t markdownReturnByte{};
};

struct FileMutationCompletion {
  BookFileMutation request;
  std::string error;
  bool needsRecovery{};
};

// Reader retains book/navigation state; SDK views own viewport layout and raster preparation.
class ReadingModel {
public:
  ReadingModel(const ReaderOptions &options, std::shared_ptr<SourceBudget> budget,
               std::shared_ptr<RasterContext> raster)
      : budget_(std::move(budget)), raster_(std::move(raster)), options_(options), activeLoad_(options.load) {
    std::string themeWarning;
    std::string layoutWarning;
    std::string viewWarning;
    std::string bookStyleWarning;

    if (options.state) {
      store_.emplace(options.stateDirectory);
      namedBookmarkStore_.emplace(store_->directory() / "bookmarks");
      recentStore_.emplace(options.stateDirectory);
      preferencesStore_.emplace(options.stateDirectory);
      layoutStore_.emplace(options.stateDirectory);
      viewStore_.emplace(options.stateDirectory);
      bookStyleStore_.emplace(options.stateDirectory);

      try {
        bookStyle = bookStyleStore_->load().value_or(BookStylePreferences{});
      } catch (const ReaderError &error) {
        bookStyleWarning = error.what();
      }

      try {
        viewOptions = viewStore_->load().value_or(DocumentViewPreferences{});
      } catch (const ReaderError &error) {
        viewWarning = error.what();
      }

      try {
        pageLayout = layoutStore_->load().value_or(PageLayout::ONE_PAGE);
      } catch (const ReaderError &error) {
        layoutWarning = error.what();
      }

      if (!options.theme) {
        try {
          themeMode = preferencesStore_->load().value_or(ThemeMode::AUTO);
        } catch (const ReaderError &error) {
          themeWarning = error.what();
        }
      }
    }

    themeMode = options.theme.value_or(themeMode);
    palette = resolveReaderTheme(themeMode);

    auto metadata =
      require(budget_->reserve({.bytes = SourceBudget::ROOT_METADATA_BYTES}), "Could not admit the page-cache ledger.");
    auto decoded = require(
      SourceBudget::create({.maxBytes = options.pageCacheMiB * 1024 * 1024 + SourceBudget::ROOT_METADATA_BYTES}),
      "Could not create the page-cache ledger.");
    auto owner = std::make_shared<DecodedBudgetOwner>(std::move(metadata), std::move(decoded));
    decodedBudget_ = std::shared_ptr<SourceBudget>(owner, owner->budget.get());

    pathDraft = pathText(options.book);
    std::optional<ManagedBookPosition> initialIdentity;

    // Resolve before constructing a scene; subsequent lookups use the catalogue worker.
    if (options.state && !options.book.empty()) {
      try {
        LibraryStore catalogue(PositionStore(options.stateDirectory).directory() / "library.sqlite");

        if (auto book = catalogue.findByPath(options.book)) {
          initialIdentity = ManagedBookPosition{catalogue.identity(), std::move(*book)};
        }
      } catch (const ReaderError &error) {
        positionPersistenceBlocked_ = true;
        initialIdentityWarning_ = "Reading without position saving: " + std::string(error.what());
      }
    }

    try {
      open(options.book, {}, {}, std::move(initialIdentity));
    } catch (const TextEncodingError &error) {
      open({});
      textEncodingCandidate = options.book;
      textEncodingSuggestion = error.suggestion;
      notice = error.what();
    }
    if (!initialIdentityWarning_.empty()) {
      notice = initialIdentityWarning_;
    }

    const auto database =
      options.state ? PositionStore(options.stateDirectory).directory() / "library.sqlite" : std::filesystem::path([] {
        std::random_device random;
        std::string key = ":memory:reader-";
        for (unsigned i = 0; i != 4; ++i)
          key += std::to_string(random()) + "-";
        return key;
      }());

    library = std::make_shared<LibraryService>(database);
    const auto downloads = !options.downloadDirectory.empty() ? options.downloadDirectory
                           : options.state ? PositionStore(options.stateDirectory).directory() / "downloads"
                                           : std::filesystem::path{};
    opds = std::make_shared<OpdsService>(database, downloads);
    rebuildCard();
    opdsVisible = !options.opds.empty();
    if (opdsVisible) {
      opdsUrlDraft = options.opds;
      opds->connect(options.opds);
    }

    for (const auto &root : options.libraryRoots)
      library->addRoot(root);

    libraryVisible = options.library;

    if (!themeWarning.empty()) {
      notice = "Theme preference ignored: " + themeWarning;
    }

    if (!layoutWarning.empty()) {
      if (!notice.empty()) {
        notice += " | ";
      }

      notice += "Reading layout preference ignored: " + layoutWarning;
    }

    if (!viewWarning.empty()) {
      if (!notice.empty()) {
        notice += " | ";
      }

      notice += "View preference ignored: " + viewWarning;
    }

    if (!bookStyleWarning.empty()) {
      if (!notice.empty()) {
        notice += " | ";
      }

      notice += "Book style preference ignored: " + bookStyleWarning;
    }
  }

  /** @brief Prepare a new book and publish its owners after successful admission.
   * @param path Native source path, or empty for the library welcome document.
   * @param encoding Requested codec override; absent uses the session load policy.
   * @param view Delimited-file presentation override. Absent preserves the view for
   * same-source encoding changes and selects TABLE for a new explicit open.
   * @param managed Worker-resolved stable publication identity; absent retains it only for the same source.
   * @param policy Internal restoration policy; normal explicit opens retain recent-history behavior.
   * @throws ReaderError On load, migration or admission failure, retaining the current book.
   */
  void open(const std::filesystem::path &path, std::optional<TextEncoding> encoding = {},
            std::optional<DelimitedView> view = {}, std::optional<ManagedBookPosition> managed = {},
            BookOpenPolicy policy = {}) {
    const auto nextFileVersion = bookFileVersion(path);
    const auto nextBookmarkVersion = bookmarkFileVersion(path);

    if (policy.expectedVersion && nextFileVersion != policy.expectedVersion) {
      throw ReaderError(ErrorCode::IO_ERROR, "Book changed during the operation; saved position was preserved.");
    }

    const bool reopeningRelinked = !relocatedSource_.empty() && path == relocatedSource_;
    auto nextLoad = reopeningRelinked ? activeLoad_ : options_.load;

    if (reopeningRelinked && !view) {
      view = delimitedView;
    }

    if (encoding)
      nextLoad.textEncoding = *encoding;
    if (policy.textMode)
      nextLoad.textMode = *policy.textMode;

    std::shared_ptr<const PageSource> nextComic;
    std::shared_ptr<CsvTableState> nextCsv;
    std::optional<BookFormat> nextBoundedFormat;
    std::optional<TextFileSource> nextTextFile;
    const auto nextView =
      view.value_or(encoding && document && sourcePath() == path ? delimitedView : DelimitedView::TABLE);
    auto nextSourceLanguage = DocumentLanguage::PLAIN;
    const portals::CodeLanguageProfile *nextSourceCode = nullptr;
    auto next = std::make_unique<Document>();

    if (path.empty()) {
      next->title = "Reader library";
      next->format = BookFormat::TEXT;
      Paragraph welcome;

      welcome.spans.push_back({.text = "F1 Library: add a folder, search by title or author, then open a book."});
      next->blocks.emplace_back(std::move(welcome));
    } else if (const auto delimiter = delimitedFileDelimiter(path)) {
      if (bookGeneration == std::numeric_limits<std::uint64_t>::max())
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Table source identity exhausted");

      auto tableLoad = nextLoad;

      tableLoad.textMode = TextMode::LITERAL;

      auto source = TextFileSource::file(path, budget_, tableLoad);

      if (nextView == DelimitedView::TEXT) {
        nextTextFile = std::move(source);
        next->textLayout = TextLayoutInfo{TextMode::LITERAL, false};
      } else {
        nextCsv = std::make_shared<CsvTableState>();
        nextCsv->epoch = bookGeneration + 1;
        nextCsv->encoding = nextLoad.textEncoding;
        nextCsv->reader = CsvFileReader::create(std::move(source), nextCsv->epoch, {.delimiter = *delimiter});
      }

      nextLoad = tableLoad;
      next->source = path;
      next->title = pathText(path.filename());
      next->format = *delimiter == DelimitedTextDelimiter::COMMA ? BookFormat::CSV : BookFormat::TSV;
    } else if (nextView == DelimitedView::TEXT &&
               (policy.restoringMarkdownSource ||
                (document && document->format == BookFormat::MARKDOWN && sourcePath() == path))) {
      nextLoad.textMode = TextMode::LITERAL;
      nextTextFile = TextFileSource::file(path, budget_, nextLoad);
      nextSourceCode = options_.syntax.mode == SyntaxMode::AUTO ? portals::findCodeLanguage("markdown") : nullptr;
      next->source = path;
      next->title = policy.restoringMarkdownSource ? pathText(path.stem()) : document->title;
      next->format = BookFormat::MARKDOWN;
      next->textLayout = TextLayoutInfo{TextMode::LITERAL, false};
    } else if (isPagedPath(path)) {
      ComicLimits comicLimits;
      comicLimits.maxPageBytes = options_.pageMiB * 1024 * 1024;
      nextComic = openPagedBook(path, comicLimits, options_.pdf, options_.djvu);
      next->source = nextComic->sourcePath();
      next->title = nextComic->title();
      next->format = nextComic->format();
    } else {
      nextBoundedFormat = boundedTextFileFormat(path);
      if (nextBoundedFormat) {
        auto boundedLoad = nextLoad;
        if (*nextBoundedFormat == BookFormat::SOURCE)
          boundedLoad.textMode = TextMode::LITERAL;
        nextTextFile = TextFileSource::file(path, budget_, boundedLoad);
        nextLoad = boundedLoad;
        nextSourceLanguage = bounded_ui::sourceLanguage(path, *nextBoundedFormat, options_.syntax);
        nextSourceCode = bounded_ui::sourceCodeProfile(path, *nextBoundedFormat, options_.syntax, nextSourceLanguage);
        next->source = path;
        next->format = *nextBoundedFormat;
        const auto title = path.stem().u8string();
        next->title.assign(reinterpret_cast<const char *>(title.data()), title.size());
        next->textLayout = TextLayoutInfo{TextMode::LITERAL, *nextBoundedFormat == BookFormat::TEXT &&
                                                               boundedLoad.textMode == TextMode::AUTO};
      } else {
        *next = loadBook(path, {}, nextLoad);
        prepareCodeHighlighting(*next, options_.syntax);
      }
    }

    // Detection is an effective codec, not a global policy for later books.
    // Keep historical AUTO bookmark IDs for BOM/validated UTF-8 while sharing
    // the explicit-codec position profile for a heuristic legacy result.
    if (!nextTextFile && nextLoad.textEncoding == TextEncoding::AUTO && next->textDecoding &&
        next->textDecoding->origin == TextEncodingOrigin::DETECTED)
      nextLoad.textEncoding = next->textDecoding->encoding;
    else if (!nextTextFile && nextLoad.textEncoding == TextEncoding::STRICT_AUTO)
      nextLoad.textEncoding = TextEncoding::AUTO;

    if (!managed && document && sourcePath() == path) {
      managed = managedPosition_;
    }

    std::optional<ReadingPosition> restored;
    std::string warning;
    bool restoresActivePosition = false;

    if (options_.state && !next->source.empty()) {
      try {
        const auto store = positionStoreFor(*next, nextLoad,
                                            nextTextFile ? std::optional(nextTextFile->requestedEncoding())
                                                         : std::optional<TextEncoding>{});

        restoresActivePosition = matchesActivePositionRecord(store, next->source, managed);

        std::vector<std::filesystem::path> missingAliases;

        if (managed) {
          for (const auto &alias : managed->book.positionAliases) {
            std::error_code error;
            const bool occupied = std::filesystem::exists(alias, error);

            if (error) {
              throw ReaderError(ErrorCode::IO_ERROR, "Cannot verify a previous book location: " + error.message());
            }

            const bool sameFile = occupied && std::filesystem::equivalent(alias, next->source, error);

            if (error) {
              throw ReaderError(ErrorCode::IO_ERROR, "Cannot verify the previous file identity: " + error.message());
            }

            if (!occupied || sameFile) {
              missingAliases.push_back(alias);
            }
          }
        }

        restored = managed ? store.loadManaged(next->source, managed->catalogue, managed->book.id, missingAliases)
                           : store.load(next->source);
      } catch (const ReaderError &error) {
        // A managed migration or malformed versioned record must never be replaced by a default autosave.
        if (managed || error.code == ErrorCode::INVALID_DOCUMENT) {
          if (restoresActivePosition) {
            activePositionRestoreRejected_ = true;
          }

          throw;
        }

        warning = error.what();
      }
    }

    if (policy.namedPosition)
      restored = policy.namedPosition;

    if (restored) {
      try {
        // A rejected numbering revision must stop opening before clamping, byte lookup or autosave.
        restored = migrateReadingPosition(std::move(*restored), *next);
      } catch (const ReaderError &) {
        if (restoresActivePosition) {
          activePositionRestoreRejected_ = true;
        }

        throw;
      }
    }

    if (nextComic && restored && restored->comicFingerprint != nextComic->fingerprint()) {
      if (policy.namedPosition)
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark pages changed; the bookmark was preserved.");
      restored.reset();
    }

    const bool markdownSwitch = !policy.namedPosition && view && document && sourcePath() == path &&
                                document->format == BookFormat::MARKDOWN && nextView != delimitedView;
    auto nextPreference = restored.value_or(ReadingPosition{});

    if (!restored) {
      // Fresh documents start at the new cover; only an actual restored mark uses the legacy map.
      nextPreference.blockLayoutVersion = next->blockLayoutVersion;
      nextPreference.alignment = bookStyle.alignment;
    }

    const bool preserveMarkdownReturn = reopeningRelinked && nextView == delimitedView;
    auto nextMarkdownReturn = preserveMarkdownReturn ? markdownReturn : std::optional<ReadingPosition>{};
    const auto savedMarkdownReturnByte = preserveMarkdownReturn ? markdownReturnByte : std::uint64_t{};
    std::uint64_t nextMarkdownReturnByte = savedMarkdownReturnByte;
    if (markdownSwitch) {
      nextPreference = bookmark();
      if (nextTextFile) {
        const auto offset = markdownSourceOffset(*document, bookmark().anchor.block);
        nextMarkdownReturn = nextPreference;
        nextMarkdownReturnByte = offset;
        nextPreference.sourceByteOffset = offset;
      } else {
        const auto sourceMark = pendingSourceSeek.value_or(currentSourceByte);
        std::size_t selected{};
        std::uint64_t best{};
        for (std::size_t block = 0; block < next->blocks.size(); ++block) {
          const auto *paragraph = std::get_if<Paragraph>(&next->blocks[block]);
          if (paragraph && paragraph->sourceByteOffset && *paragraph->sourceByteOffset <= sourceMark &&
              *paragraph->sourceByteOffset >= best) {
            selected = block;
            best = *paragraph->sourceByteOffset;
          }
        }
        nextPreference.anchor = {selected, 0};
        nextPreference.textByteOffset = 0;
        nextPreference.generatedImageFraction.reset();
        nextPreference.sourceByteOffset.reset();
        if (markdownReturn && sourceMark == markdownReturnByte)
          nextPreference = *markdownReturn;
      }
    }
    if (options_.columns)
      nextPreference.columns = *options_.columns;
    if (options_.alignment)
      nextPreference.alignment = *options_.alignment;
    if (!options_.images)
      nextPreference.images = false;

    if (nextTextFile) {
      nextPreference.generatedImageFraction.reset();
      nextPreference.anchor = {};
      nextPreference.pageId.clear();
      nextPreference.pageView = {};
      nextPreference.comicFingerprint = 0;
      nextPreference.textByteOffset.reset();
    }

    if (policy.namedPosition && nextTextFile &&
        (!nextPreference.sourceByteOffset || !nextFileVersion ||
         *nextPreference.sourceByteOffset > nextFileVersion->size)) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark source byte is unavailable; bookmark preserved.");
    }
    if (policy.namedPosition && !nextComic && !nextTextFile && !nextCsv &&
        (nextPreference.anchor.block >= next->blocks.size() || nextPreference.sourceByteOffset ||
         !nextPreference.pageId.empty())) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark text block is unavailable; bookmark preserved.");
    }

    std::size_t nextPage{};
    if (nextComic && restored) {
      const auto entries = nextComic->pages();
      const auto found = std::ranges::find(entries, restored->pageId, &PageInfo::id);

      if (policy.namedPosition && found == entries.end())
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark page is unavailable; bookmark preserved.");

      nextPage = found != entries.end() ? static_cast<std::size_t>(found - entries.begin())
                                        : std::min(restored->anchor.block, entries.size() - 1);
    }

    auto nextSdk = require(PortalsDocument::create(std::move(next), budget_, raster_), "Could not admit the book.");
    PortalsDocumentPresentation nextPresentation{nextPreference.alignment, nextPreference.images, {}, palette};
    if (!nextTextFile && !nextComic) {
      nextPresentation.bookStyle = bookStyle;
    }
    require(nextSdk.setPresentation(nextPresentation), "Could not set book presentation.");
    const bool nextSpread = fixedSpreadActive && pageLayout == PageLayout::TWO_PAGES && nextPreference.images;
    // Non-paged presentations already share an inert image source. Reusing it
    // avoids admitting a duplicate consumer while the old scene is still pinned.
    auto nextPageResult =
      !nextComic && !comic && pageSource
        ? std::expected<std::shared_ptr<ImageViewportSource>, SourceError>(pageSource)
        : createPortalsPage(nextComic, nextSpread ? nextPage - nextPage % 2 : nextPage, budget_, raster_, pageLimits(),
                            tileLimits(), decodedBudget_, {.twoPages = nextSpread, .background = palette.background});
    if (!nextPageResult) {
      const auto usage = budget_->usage();
      throw ReaderError(ErrorCode::IO_ERROR,
                        std::format("Could not admit the page source (source error {}, bytes {}/{}, consumers {}/{}).",
                                    static_cast<int>(nextPageResult.error()), usage.bytes, budget_->options().maxBytes,
                                    usage.consumers, budget_->options().maxConsumers));
    }
    auto nextPageSource = std::move(*nextPageResult);
    std::optional<MixedAnchor> nextAnchor;

    if (!nextTextFile && !nextComic && !nextSdk.document()->blocks.empty()) {
      const auto block = std::min(nextPreference.anchor.block, nextSdk.document()->blocks.size() - 1);
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
      // An explicit generated-image mark must not pass through legacy paragraph-byte conversion.
      if (nextPreference.generatedImageFraction &&
          std::holds_alternative<Paragraph>(nextSdk.document()->blocks[block])) {
        nextAnchor = require(nextSdk.anchor(block), "Could not restore the generated graphic.");
        const auto row = std::visit(
          [](const auto &position) {
            return position.block;
          },
          nextAnchor->position);

        nextAnchor->position = MixedImagePosition{row, *nextPreference.generatedImageFraction};
      }

#endif
      if (!nextAnchor && nextPreference.generatedImageFraction) {
        nextAnchor = require(nextSdk.anchor(block), "Could not restore the graphic block as text.");
      }

      // Legacy conversion belongs to explicit loading, before publication. Frame hooks never scan a paragraph.
      if (!nextAnchor && nextPreference.textByteOffset) {
        auto exact = nextSdk.verifiedAnchor(block, *nextPreference.textByteOffset);
        if (exact) {
          nextAnchor = *exact;
        } else if (exact.error() == SourceError::INVALID_CURSOR || exact.error() == SourceError::ROW_NOT_FOUND) {
          if (policy.namedPosition)
            throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark text byte is unavailable; bookmark preserved.");
          nextPreference.textByteOffset.reset();
          warning = "Saved text position was invalid; restored the legacy position.";
        } else {
          require(std::move(exact), "Could not validate the saved text position.");
        }
      }
      if (!nextAnchor)
        nextAnchor = require(nextSdk.legacyAnchor(block, nextPreference.anchor.fraction),
                             "Could not restore the legacy bookmark.");
    }

    if (policy.expectedVersion && bookFileVersion(path) != policy.expectedVersion) {
      throw ReaderError(ErrorCode::IO_ERROR, "Book changed while reopening; saved position was preserved.");
    }
    save();
    loadedFileVersion_ = nextFileVersion;
    loadedBookmarkVersion_ = nextBookmarkVersion;
    namedBookmarkContext_.reset();
    namedBookmarkLookup.reset();
    namedBookmarkJump.reset();
    pendingTableBookmark.reset();
    managedPosition_ = std::move(managed);
    relocatedSource_.clear();
    activeLoad_ = nextLoad;
    textEncodingCandidate.reset();
    textEncodingSuggestion.reset();
    comic = std::move(nextComic);
    csv = std::move(nextCsv);
    delimitedView = nextView;
    markdownReturn = nextMarkdownReturn;
    markdownReturnByte = nextMarkdownReturnByte;
    comicPage = nextPage;
    if (sdk)
      (void)sdk->cancelCode();
    sdk = std::move(nextSdk);
    tableFirstColumn = 0;
    textFile = std::move(nextTextFile);
    boundedLanguage = nextSourceLanguage;
    boundedCodeProfile = nextSourceCode;
    pageSource = std::move(nextPageSource);
    fixedSpreadActive = nextSpread;
    pageSourceBackground = palette.background;
    document = sdk->document();
    preference = std::move(nextPreference);
    comicView = preference.pageView;
    currentText = nextAnchor;
    pendingReveal = nextAnchor;
    currentSourceByte = 0;
    pendingSourceSeek = textFile ? preference.sourceByteOffset : std::optional<std::uint64_t>{};
    pendingRows = 0;
    pendingTextPages = 0;
    textPageIntentChanged = false;
    deferredComicFraction.reset();
    comicScroll.clear();
    pendingPan = {};
    selectLink.reset();
    followLink = false;
    settingsChanged = false;
    resetPagePan = false;
    comicReady = false;
    comicPlacement.reset();
    comicFraction = 0;
    pendingComicFraction = comic ? std::optional(preference.anchor.fraction) : std::nullopt;
    pageChanged = true;
    dirty = true;
    selectedLink.clear();
    history.clear();
    contents = contentsSidebar = recentVisible = false;
    tocIndex = 0;
    searchMatch = {};
    pendingSearchJump = false;
    resumeSearch = false;
    searchOrigin.reset();
    searchOriginContents = false;
    boundedLastSearchQuery.clear();
    resumeBoundedSearch = false;
    boundedSearchOrigin.reset();
    boundedSearchOriginContents = false;
    unavailableImagesWarned = false;
    notice = std::move(warning);
    hasText = hasInternalLinks = hasTables = false;
    hasIllustrations = static_cast<bool>(comic);

    if (textFile) {
      hasText = true;
    } else {
      for (const auto &block : document->blocks) {
        if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
          hasTables = hasTables || !paragraph->tableCells.empty();

          for (const auto &span : paragraph->spans) {
            hasText = hasText || span.text.find_first_not_of(" \t\r\n") != std::string::npos;
            hasInternalLinks = hasInternalLinks || (!span.link.empty() && document->anchors.contains(span.link));
          }
        } else {
          hasIllustrations = true;
        }
      }
    }

    if (recentStore_ && policy.recordRecent && !document->source.empty()) {
      try {
        if (managedPosition_) {
          for (const auto &alias : managedPosition_->book.positionAliases) {
            std::error_code error;

            const bool exists = std::filesystem::exists(alias, error);
            const bool sameFile = exists && !error && std::filesystem::equivalent(alias, document->source, error);

            if (!error && (!exists || sameFile)) {
              recentStore_->relocate(alias, document->source);
            }
          }
        }

        recentStore_->remember(document->source, document->title, document->format);
        recentBooks = recentStore_->load();
      } catch (const ReaderError &error) {
        notice = std::string("Recent books: ") + error.what();
      }
    }

    ++bookGeneration;
    unsaved = true;
    // Only a completed replacement/recovery retires the old view's rejected-record write barrier.
    activePositionRestoreRejected_ = false;
  }

  template <class T, class E> static T require(std::expected<T, E> result, const char *message) {
    if (!result)
      throw ReaderError(ErrorCode::IO_ERROR, message);
    if constexpr (!std::is_void_v<T>)
      return std::move(*result);
  }

  ui::DocumentSource boundedDocumentSource() const {
    if (textFile)
      return ui::document(textFile->source());
    return ui::document(std::make_shared<const std::string>(), budget_);
  }

  /** @return Whether the current document can switch between table and literal source views. */
  /** @brief Retain the requested codec policy across presentation changes.
   * @return Active table/source codec, or the effective reading load policy.
   */
  TextEncoding viewEncoding() const noexcept {
    return csv ? csv->encoding : textFile ? textFile->requestedEncoding() : activeLoad_.textEncoding;
  }

  bool isDelimited() const noexcept {
    return document && (document->format == BookFormat::CSV || document->format == BookFormat::TSV);
  }

  bool recentAvailable() const {
    return recentStore_.has_value();
  }

  void reloadRecent() {
    if (recentStore_) {
      recentBooks = recentStore_->load();
      recentIndex = 0;
    }
  }

  std::size_t contentsCount() const {
    return comic ? (comic->outline().empty() ? comic->pages().size() : comic->outline().size())
                 : document->contents.size();
  }

  std::string pageContentsTitle(std::size_t index) const {
    if (!comic->outline().empty())
      return comic->outline()[index].title;
    return comic->format() == BookFormat::PDF || comic->format() == BookFormat::DJVU
             ? std::format("Page {}", index + 1)
             : std::format("{} {}", index + 1, comic->pages()[index].id);
  }

  unsigned pageContentsDepth(std::size_t index) const {
    return comic->outline().empty() ? 0 : comic->outline()[index].depth;
  }

  std::size_t contentsPage(std::size_t index) const {
    return comic->outline().empty() ? index : comic->outline()[index].page;
  }

  bool fullPageContents() const {
    return contents && !contentsSidebar;
  }

  void moveContents(long long amount) {
    notice.clear();
    if (contentsCount())
      tocIndex = static_cast<std::size_t>(std::clamp<long long>(static_cast<long long>(tocIndex) + amount, 0,
                                                                static_cast<long long>(contentsCount() - 1)));
  }

  void dismissContents() {
    notice.clear();
    contents = contents && contentsSidebar;
  }

  /** @brief Check eligibility without source I/O.
   * @param capture Require a committed viewport mark as well as an open book.
   * @return Whether named-bookmark operations are eligible, without filesystem work.
   */
  bool canNamedBookmarks(bool capture = false) const {
    if (!namedBookmarkStore_ || !document || sourcePath().empty() || !loadedBookmarkVersion_ || libraryVisible ||
        positionPersistenceBlocked_ || activePositionRestoreRejected_ || pendingFileMutation || inFlightFileMutation ||
        relocationTicket)
      return false;
    if (!capture)
      return true;
    if (namedBookmarkLookup || libraryOpenRequest || resolvedLibraryOpen)
      return false;
    if (csv)
      return csv->window && csv->row < csv->window->rows().size() &&
             csv->window->info().navigationGeneration == csv->generation;
    if (textFile)
      return boundedSourceGeneration == bookGeneration && !pendingSourceSeek && pendingRows == 0;
    if (comic)
      return !comic->pages().empty() && (!preference.images || comicReady) && !pageChanged && !settingsChanged &&
             !layoutChanged && !pendingPan.x && !pendingPan.y;

    return currentText && !pendingReveal && pendingTextPages == 0;
  }

  /** @brief Capture the active representation policy.
   * @return Owning presentation context; source bytes never depend on wrapping.
   */
  BookmarkPresentation namedPresentation() const {
    BookmarkPresentation value;

    value.view = csv ? BookmarkView::TABLE : textFile ? BookmarkView::SOURCE : BookmarkView::READING;
    value.encoding = viewEncoding();
    value.textMode = document && document->textLayout ? document->textLayout->mode : activeLoad_.textMode;
    if (csv && csv->window && csv->row < csv->window->rows().size())
      value.table = TableBookmarkPosition{csv->window->rows()[csv->row].ordinal, csv->column};

    return value;
  }

  /** @brief Capture a committed location without scanning the source.
   * @return Bounded owning mark/excerpt for the last accepted reading location.
   */
  Bookmark captureNamedBookmark() const {
    if (!canNamedBookmarks(true))
      throw ReaderError(ErrorCode::IO_ERROR, "Wait for the reading position before adding a bookmark.");

    Bookmark result;

    result.position = bookmark();
    result.presentation = namedPresentation();
    if (csv) {
      result.title = std::format("Record {}, column {}", result.presentation.table->record + 1,
                                 result.presentation.table->column + 1);
    } else if (textFile) {
      result.title = std::format("Byte {}", currentSourceByte);
    } else if (comic) {
      result.title = std::format("Page {}", comicPage + 1);
    } else {
      const auto block = result.position.anchor.block;
      std::size_t preceding{};

      for (const auto &entry : document->contents) {
        const auto found = document->anchors.find(entry.target);

        if (found != document->anchors.end() && found->second <= block && found->second >= preceding) {
          preceding = found->second;
          result.title = bookmarkTextPrefix(entry.title, 180);
        }
      }

      if (block < document->blocks.size()) {
        if (const auto *paragraph = std::get_if<Paragraph>(&document->blocks[block])) {
          auto skip = result.position.textByteOffset.value_or(0);
          std::string preview;

          for (const auto &span : paragraph->spans) {
            if (skip >= span.text.size()) {
              skip -= span.text.size();
              continue;
            }

            const auto bytes = std::string_view(span.text).substr(static_cast<std::size_t>(skip));

            preview.append(bytes.substr(0, std::min<std::size_t>(240 - preview.size(), bytes.size())));
            skip = 0;
            if (preview.size() == 240)
              break;
          }

          result.excerpt = bookmarkTextPrefix(preview, 236);
        } else if (const auto *image = std::get_if<ImageBlock>(&document->blocks[block])) {
          result.excerpt = bookmarkTextPrefix(image->alternative, 236);
        }
      }

      if (result.title.find_first_not_of(" \t\r\n") == std::string::npos)
        result.title =
          !result.excerpt.empty() ? bookmarkTextPrefix(result.excerpt, 180) : std::format("Block {}", block + 1);
    }

    return result;
  }

  /** @brief Queue catalogue identity resolution for a captured bookmark intent.
   * @param add Capture a new mark; otherwise prepare the current book's list.
   * Library identity is resolved by its existing worker before any bookmark mutation.
   */
  void requestNamedBookmarks(bool add) {
    if (!canNamedBookmarks(add) || libraryOpenRequest || resolvedLibraryOpen || namedBookmarkLookup)
      throw ReaderError(ErrorCode::IO_ERROR, "Bookmarks are unavailable while the book is changing.");

    NamedBookmarkRequest request;

    request.generation = bookGeneration;
    request.add = add;
    request.book.path = sourcePath();
    request.book.expectedSize = loadedBookmarkVersion_->size;
    request.book.expectedModified = loadedBookmarkVersion_->modified;
    if (add)
      request.mark = captureNamedBookmark();
    request.ticket = library->requestResolve(request.book.path);
    namedBookmarkLookup = std::move(request);
    library->start();
    notice = add ? "Adding bookmark..." : "Opening bookmarks...";
  }

  /** @brief Admit only the matching book and catalogue completion.
   * @param state Latest library worker result.
   * @return Whether the bookmark modal should open.
   */
  bool completeNamedBookmarkLookup(const LibraryState &state) {
    if (!namedBookmarkLookup || (!state.failed && state.resolveGeneration != namedBookmarkLookup->ticket))
      return false;

    auto request = std::move(*namedBookmarkLookup);

    namedBookmarkLookup.reset();
    try {
      if (state.failed || !state.resolveError.empty())
        throw ReaderError(ErrorCode::IO_ERROR, state.failed ? state.error : state.resolveError);
      if (request.generation != bookGeneration || request.book.path != sourcePath() ||
          state.resolvePath != request.book.path)
        throw ReaderError(ErrorCode::IO_ERROR, "Book changed before bookmarks were ready.");
      if (state.resolvedBook) {
        request.book.managed = BookmarkManagedIdentity{state.catalogueIdentity, state.resolvedBook->id};
        request.book.legacyPaths = state.resolvedBook->positionAliases;
      }

      namedBookmarkContext_ = std::move(request.book);
      if (request.add) {
        (void)namedBookmarkStore_->add(*namedBookmarkContext_, request.mark.title, request.mark.excerpt,
                                       request.mark.position, request.mark.presentation);
        notice = "Bookmark added";
        return false;
      }

      notice.clear();
      return true;
    } catch (const ReaderError &error) {
      notice = "Bookmarks: " + std::string(error.what());
      return false;
    }
  }

  /** @brief Read marks using the admitted current book identity.
   * @return Checked owning list for the already resolved current source.
   */
  std::vector<Bookmark> listNamedBookmarks() const {
    if (!canNamedBookmarks() || !namedBookmarkContext_ || bookmarkUi->bookGeneration != bookGeneration)
      throw ReaderError(ErrorCode::IO_ERROR, "Book changed; reopen Bookmarks.");

    return namedBookmarkStore_->list(*namedBookmarkContext_);
  }

  /** @brief Add the last committed location from the bookmark modal.
   * @return New globally stable ID; the modal's existing book context is retained.
   */
  BookmarkId addNamedBookmark() {
    const auto mark = captureNamedBookmark();

    if (!namedBookmarkContext_ || bookmarkUi->bookGeneration != bookGeneration)
      throw ReaderError(ErrorCode::IO_ERROR, "Book changed; reopen Bookmarks.");

    return namedBookmarkStore_->add(*namedBookmarkContext_, mark.title, mark.excerpt, mark.position, mark.presentation);
  }

  /** @brief Rename one stable mark without replacing its location.
   * @param id Stable ID from the visible snapshot.
   * @param title Owning caller's chosen name.
   */
  void renameNamedBookmark(BookmarkId id, const std::string &title) {
    if (!namedBookmarkContext_ || bookmarkUi->bookGeneration != bookGeneration)
      throw ReaderError(ErrorCode::IO_ERROR, "Book changed; reopen Bookmarks.");
    if (!namedBookmarkStore_->rename(*namedBookmarkContext_, id, title))
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark no longer exists; reopen the list.");
  }

  /** @brief Remove one mark by its stable identity.
   * @param id Stable ID; an outdated row can never remove another bookmark.
   */
  void eraseNamedBookmark(BookmarkId id) {
    if (!namedBookmarkContext_ || bookmarkUi->bookGeneration != bookGeneration)
      throw ReaderError(ErrorCode::IO_ERROR, "Book changed; reopen Bookmarks.");
    if (!namedBookmarkStore_->erase(*namedBookmarkContext_, id))
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark no longer exists; reopen the list.");
  }

  /** @brief Restore a checked mark outside widget dispatch borrows.
   * @param id Existing mark, resolved again under the store's source/version checks.
   */
  void jumpNamedBookmark(BookmarkId id) {
    const auto marks = listNamedBookmarks();
    const auto found = std::ranges::find(marks, id, &Bookmark::id);

    if (found == marks.end())
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark no longer exists; reopen the list.");

    const Bookmark mark = *found;
    auto position = mark.position;
    const auto current = namedPresentation();
    const bool sameView = current.view == mark.presentation.view &&
                          (comic || current.encoding == mark.presentation.encoding) &&
                          (document->format != BookFormat::TEXT || current.textMode == mark.presentation.textMode);

    if (mark.presentation.view == BookmarkView::TABLE && (!isDelimited() || !mark.presentation.table))
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark needs a CSV/TSV table.");

    if (!sameView) {
      const auto context = *namedBookmarkContext_;
      const auto identity = managedPosition_;

      position.alignment = preference.alignment;
      position.columns = preference.columns;
      position.images = preference.images;
      open(sourcePath(), mark.presentation.encoding,
           mark.presentation.view == BookmarkView::SOURCE ? DelimitedView::TEXT : DelimitedView::TABLE, identity,
           {.restoringMarkdownSource =
              mark.presentation.view == BookmarkView::SOURCE && document->format == BookFormat::MARKDOWN,
            .recordRecent = false,
            .expectedVersion = loadedFileVersion_,
            .namedPosition = position,
            .textMode = mark.presentation.textMode});
      namedBookmarkContext_ = context;
      bookmarkUi->bookGeneration = bookGeneration;
    } else if (csv) {
      // Finite table navigation is admitted by the scene-owned controller after dispatch.
    } else if (textFile) {
      if (!position.sourceByteOffset || *position.sourceByteOffset > loadedBookmarkVersion_->size)
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark source byte is unavailable.");
      remember();
      restoreBookmark(position);
    } else if (comic) {
      const auto page = std::ranges::find(comic->pages(), position.pageId, &PageInfo::id);

      if (position.comicFingerprint != comic->fingerprint() || page == comic->pages().end())
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark pages changed; bookmark preserved.");
      position.anchor.block = static_cast<std::size_t>(page - comic->pages().begin());
      remember();
      restoreBookmark(position);
    } else {
      position = migrateReadingPosition(std::move(position), *document);
      if (position.anchor.block >= document->blocks.size() || position.sourceByteOffset || !position.pageId.empty())
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark text block is unavailable.");
      if (position.textByteOffset)
        (void)require(sdk->verifiedAnchor(position.anchor.block, *position.textByteOffset),
                      "Bookmark text byte is unavailable.");
      remember();
      restoreBookmark(position);
    }

    if (mark.presentation.view == BookmarkView::TABLE)
      pendingTableBookmark = mark.presentation.table;
    contents = contentsSidebar = recentVisible = false;
    notice = "Bookmark opened";
  }

  int wheelLines() const noexcept {
    return comic ? options_.comicWheelLines : TEXT_WHEEL_LINES;
  }

  ReadingPosition bookmark() const {
    auto value = preference;

    value.blockLayoutVersion = document ? document->blockLayoutVersion : 0;
    value.sourceByteOffset.reset();
    value.generatedImageFraction.reset();
    if (textFile) {
      value.anchor = {};
      value.pageId.clear();
      value.pageView = {};
      value.comicFingerprint = 0;
      value.textByteOffset.reset();
      value.sourceByteOffset = currentSourceByte;
      return value;
    }

    if (comic) {
      value.anchor = {comicPage, pendingComicFraction.value_or(comicFraction)};
      value.pageId = comic->pages()[comicPage].id;
      value.comicFingerprint = comic->fingerprint();
      value.pageView = comicView;
      value.textByteOffset.reset();
    } else if (currentText) {
      std::visit(
        [&](const auto &position) {
          value.anchor.block = static_cast<std::size_t>(position.block.value - 1);
          using Position = std::decay_t<decltype(position)>;
          if constexpr (std::same_as<Position, MixedTextPosition>) {
            value.textByteOffset = position.byteOffset;
            value.anchor.fraction = 0;
          } else {
            value.textByteOffset.reset();
            value.anchor.fraction = static_cast<double>(position.fraction) / MixedImagePosition::IMAGE_END;
            if (std::holds_alternative<Paragraph>(document->blocks[value.anchor.block])) {
              value.generatedImageFraction = position.fraction;
            }
          }
        },
        currentText->position);
      value.pageId.clear();
      value.comicFingerprint = 0;
      value.pageView = {};
    }
    return value;
  }

  void restoreBookmark(const ReadingPosition &value) {
    pendingTextPages = 0;
    deferredComicFraction.reset();
    if (textFile) {
      pendingRows = 0;
      pendingSourceSeek = value.sourceByteOffset.value_or(0);
      unsaved = true;
      return;
    }

    if (comic) {
      comicScroll.clear();
      pendingPan = {};
      comicPageBy(static_cast<long long>(value.anchor.block) - static_cast<long long>(comicPage));
      comicView = value.pageView;
      pendingComicFraction = value.anchor.fraction;
      pageChanged = true;
    } else if (!document->blocks.empty()) {
      pendingReveal =
        require(sdk->anchor(value.anchor.block, value.textByteOffset.value_or(0)), "Could not restore text history.");
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
      if (value.generatedImageFraction && std::holds_alternative<Paragraph>(document->blocks[value.anchor.block])) {
        const auto row = std::visit(
          [](const auto &position) {
            return position.block;
          },
          pendingReveal->position);

        pendingReveal->position = MixedImagePosition{row, *value.generatedImageFraction};
      }
#endif
      if (auto *image = std::get_if<MixedImagePosition>(&pendingReveal->position)) {
        image->fraction = value.generatedImageFraction.value_or(
          static_cast<std::uint32_t>(std::clamp(value.anchor.fraction, 0.0, 1.0) * MixedImagePosition::IMAGE_END));
      }
    }
    unsaved = true;
  }

  void remember() {
    if (history.size() == MAX_HISTORY)
      history.erase(history.begin());
    history.push_back(bookmark());
  }

  std::size_t displayedPage(std::size_t active) const noexcept {
    return fixedSpreadActive ? active - active % 2 : active;
  }

  PortalsPagePresentation pagePresentation() const noexcept {
    return {.twoPages = fixedSpreadActive, .background = palette.background};
  }

  long long pageStepRows() const noexcept {
    if (!comic && !fullPageContents() && effectiveTextColumns == 2) {
      return static_cast<long long>(std::max<std::size_t>(1, textVisibleRows));
    }

    return static_cast<long long>(std::max<std::size_t>(1, pageRows > PAGE_OVERLAP ? pageRows - PAGE_OVERLAP : 1));
  }

  void scrollPage() {
    // Space scrolls within a raster viewport; PageDown turns its page/spread.
    if (comic && !fullPageContents()) {
      move(pageStepRows());
    } else {
      pageBy(1);
    }
  }

  void pageBy(int direction) {
    if (!direction) {
      return;
    }

    notice.clear();

    if (fullPageContents()) {
      move((direction > 0 ? 1 : -1) * pageStepRows());
    } else if (comic) {
      turnFixedPage(direction);
    } else {
      // Keep page intent independent of accepted metrics until the current
      // allocation has completed its own native layout.
      pendingTextPages =
        std::clamp(pendingTextPages + (direction > 0 ? 1 : -1), -MAX_PENDING_TEXT_PAGES, MAX_PENDING_TEXT_PAGES);
      textPageIntentChanged = true;
    }
  }

  bool sourceView() const noexcept {
    return textFile && document && (document->format == BookFormat::SOURCE || document->format == BookFormat::MARKDOWN);
  }

  bool sourceNumbersVisible() const noexcept {
    return sourceView() && viewOptions.sourceLineNumbers;
  }

  int readingMaximumWidth() const noexcept {
    return viewOptions.readingWidth == ReadingWidthMode::FULL_WIDTH
             ? DEFAULT_VIEWPORT_POLICY.width.maximum
             : documentViewportColumns(preference.columns, pageLayout == PageLayout::TWO_PAGES ? 2 : 1);
  }

  bool sourceWrapEnabled() const noexcept {
    return !sourceView() || viewOptions.sourceWidth != SourceWidthMode::NO_WRAP;
  }

  int boundedMaximumWidth() const noexcept {
    if (!sourceView())
      return readingMaximumWidth();
    // The pinned SDK uses a fixed nine-cell physical-line-number gutter.
    constexpr int SOURCE_NUMBER_GUTTER_CELLS = 9;
    return viewOptions.sourceWidth == SourceWidthMode::COLUMN
             ? preference.columns + (sourceNumbersVisible() ? SOURCE_NUMBER_GUTTER_CELLS : 0)
             : DEFAULT_VIEWPORT_POLICY.width.maximum;
  }

  bool widthModeAvailable() const noexcept {
    return !comic && !csv && !libraryVisible && !cardVisible;
  }

  std::string widthModeCaption() const {
    if (sourceView()) {
      return viewOptions.sourceWidth == SourceWidthMode::COLUMN       ? "Source width: Column"
             : viewOptions.sourceWidth == SourceWidthMode::FULL_WIDTH ? "Source width: Full window"
                                                                      : "Source width: No wrap";
    }

    return viewOptions.readingWidth == ReadingWidthMode::COLUMN ? "Reading width: Column"
                                                                : "Reading width: Full window";
  }

  void cycleWidthMode() {
    if (!widthModeAvailable()) {
      return;
    }

    if (sourceView()) {
      selectSourceWidth(viewOptions.sourceWidth == SourceWidthMode::COLUMN       ? SourceWidthMode::FULL_WIDTH
                        : viewOptions.sourceWidth == SourceWidthMode::FULL_WIDTH ? SourceWidthMode::NO_WRAP
                                                                                 : SourceWidthMode::COLUMN);
    } else {
      selectReadingWidth(viewOptions.readingWidth == ReadingWidthMode::COLUMN ? ReadingWidthMode::FULL_WIDTH
                                                                              : ReadingWidthMode::COLUMN);
    }
  }

  void selectReadingWidth(ReadingWidthMode mode) {
    if (viewOptions.readingWidth == mode)
      return;
    viewOptions.readingWidth = mode;
    if (!textFile && !comic)
      pendingReveal = currentText;
    layoutChanged = true;
    saveViewOptions();
  }

  void selectSourceWidth(SourceWidthMode mode) {
    if (viewOptions.sourceWidth == mode)
      return;
    viewOptions.sourceWidth = mode;
    layoutChanged = true;
    saveViewOptions();
  }

  void selectGraphicFont(bool formula) {
    auto &choice = formula ? viewOptions.formulaFont : viewOptions.labelFont;

    choice = nextGraphicFont(choice);
    saveViewOptions();
  }

  void saveViewOptions() {
    dirty = true;

    if (!viewStore_) {
      return;
    }

    try {
      viewStore_->save(viewOptions);
    } catch (const ReaderError &error) {
      notice = "View changed, but preference was not saved: " + std::string(error.what());
    }
  }

  void saveBookStyle() {
    if (!textFile && !comic) {
      pendingReveal = currentText;
    }
    dirty = true;

    if (!bookStyleStore_) {
      return;
    }

    try {
      bookStyleStore_->save(bookStyle);
    } catch (const ReaderError &error) {
      notice = "Book style changed, but preference was not saved: " + std::string(error.what());
    }
  }

  void selectPageLayout(PageLayout selected) {
    comicScroll.clear();
    pendingPan = {};
    pageLayout = selected;
    layoutChanged = true;
    notice = selected == PageLayout::TWO_PAGES ? "Reading layout: Two pages" : "Reading layout: One page";

    if (layoutStore_) {
      try {
        layoutStore_->save(selected);
      } catch (const ReaderError &error) {
        notice = "Reading layout changed, but preference was not saved: " + std::string(error.what());
      }
    }
  }

  void rebindFixedSpread(bool enabled) {
    const auto fraction = pendingComicFraction.value_or(comicFraction);
    const auto first = enabled ? comicPage - comicPage % 2 : comicPage;
    const bool colorChanged = enabled && pageSourceBackground != palette.background;
    auto source = require(createPortalsPage(comic, first, budget_, raster_, pageLimits(), tileLimits(), decodedBudget_,
                                            {.twoPages = enabled, .background = palette.background}),
                          "Could not admit the page spread.");

    pageSource = std::move(source);
    comicScroll.clear();
    fixedSpreadActive = enabled;
    pageSourceBackground = palette.background;
    pageBackgroundChanged = colorChanged;
    comicView.offsetX = comicView.offsetY = 0;
    pendingPan = {};
    pendingComicFraction = fraction;
    comicReady = false;
    pageChanged = true;
  }

  void turnFixedPage(int direction) {
    comicScroll.clear();

    if (!comic || !direction) {
      return;
    }

    if (!fixedSpreadActive) {
      comicPageBy(direction);

      return;
    }

    const auto first = static_cast<long long>(displayedPage(comicPage));
    const auto lastFirst = static_cast<long long>((comic->pages().size() - 1) / 2 * 2);
    const auto nextFirst = std::clamp(first + (direction > 0 ? 2 : -2), 0LL, lastFirst);

    if (nextFirst == first) {
      return;
    }

    const auto active =
      std::min<std::size_t>(static_cast<std::size_t>(nextFirst) + comicPage % 2, comic->pages().size() - 1);

    comicPageBy(static_cast<long long>(active) - static_cast<long long>(comicPage));
  }

  void comicPageBy(long long delta) {
    notice.clear();
    if (!comic)
      return;
    const auto next = static_cast<std::size_t>(std::clamp<long long>(
      static_cast<long long>(comicPage) + delta, 0, static_cast<long long>(comic->pages().size() - 1)));
    if (next == comicPage)
      return;
    // Cold construction precedes the visible page identity update.
    auto source = require(createPortalsPage(comic, displayedPage(next), budget_, raster_, pageLimits(), tileLimits(),
                                            decodedBudget_, pagePresentation()),
                          "Could not admit the next page.");
    pageSource = std::move(source);
    comicScroll.clear();
    comicPage = next;
    comicView.offsetX = comicView.offsetY = 0;
    pendingPan = {};
    settingsChanged = false;
    resetPagePan = false;
    pendingComicFraction.reset();
    deferredComicFraction.reset();
    comicFraction = 0;
    comicReady = false;
    pageChanged = unsaved = true;
  }

  void move(long long amount) {
    notice.clear();
    if (!amount)
      return;
    if (fullPageContents()) {
      moveContents(amount);
      return;
    }
    if (!comic) {
      pendingRows = std::clamp<std::int64_t>(pendingRows + std::clamp<long long>(amount, -4096, 4096), -4096, 4096);
    } else if (!preference.images) {
      turnFixedPage(amount > 0 ? 1 : -1);
    } else {
      comicScroll.addRows(amount);
      drainComicScroll();
    }
  }

  void drainComicScroll() {
    const auto intent = comicScroll.take(comicReady && comicPlacement.has_value());

    if (intent.rows && ((intent.rows < 0 && comicPlacement->atTop) || (intent.rows > 0 && comicPlacement->atBottom))) {
      const auto previous = comicPage;

      turnFixedPage(intent.rows > 0 ? 1 : -1);

      if (previous != comicPage) {
        if (intent.rows < 0) {
          pendingComicFraction = 1;
        }

        // The remainder belongs to the old geometry, not the next spread. Keep
        // the barrier through a backward landing's second (bottom) preparation.
        comicScroll.beginBoundary();
      }

      return;
    }

    if (intent.rows || intent.y) {
      pendingComicFraction.reset();
      if (deferredComicFraction) {
        deferredComicFraction.reset();
        comicFraction = 0;
      }
    }

    pendingPan.x += intent.x;
    pendingPan.y += intent.y + intent.rows * comicCell.height;

    if (pendingPan.x || pendingPan.y) {
      comicReady = false;
    }
  }

  void panComic(int horizontal, int vertical) {
    if (comic) {
      comicScroll.addPan(horizontal, vertical);
      drainComicScroll();
    }
  }

  void zoomComic(int direction) {
    if (!comic)
      return;
    comicScroll.clear();
    pendingPan = {};
    pendingComicFraction.reset();
    comicView.zoomPercent = std::clamp(comicView.zoomPercent + direction * 25, 25, 800);
    comicReady = false;
    settingsChanged = unsaved = true;
  }

  void fitComic() {
    if (!comic)
      return;
    comicScroll.clear();
    pendingComicFraction.reset();
    deferredComicFraction.reset();
    comicFraction = 0;
    comicView.fit = comicView.fit == PageFit::PAGE ? PageFit::WIDTH : PageFit::PAGE;
    comicView.zoomPercent = 100;
    comicView.offsetX = comicView.offsetY = 0;
    pendingPan = {};
    pendingComicFraction = 0;
    resetPagePan = true;
    comicReady = false;
    settingsChanged = unsaved = true;
  }

  void edge(bool end) {
    notice.clear();
    pendingTextPages = 0;
    if (fullPageContents()) {
      tocIndex = end && contentsCount() ? contentsCount() - 1 : 0;
      return;
    }
    if (comic) {
      comicScroll.clear();
      pendingPan = {};
      comicPageBy(end ? static_cast<long long>(comic->pages().size()) : -static_cast<long long>(comic->pages().size()));
      // Home/End explicitly select the beginning of their boundary page even
      // when that page is already active and no new source is constructed.
      deferredComicFraction.reset();
      comicFraction = 0;
      pendingComicFraction = 0;
      pendingPan = {};
      comicReady = false;
      return;
    }
    if (document->blocks.empty())
      return;
    const auto block = end ? document->blocks.size() - 1 : 0;
    std::uint64_t offset{};
    if (end)
      if (const auto *paragraph = std::get_if<Paragraph>(&document->blocks[block])) {
        for (const auto &span : paragraph->spans)
          offset += span.text.size();
      }
    pendingReveal = require(sdk->anchor(block, offset), "Could not locate document boundary.");
    if (end)
      if (auto *image = std::get_if<MixedImagePosition>(&pendingReveal->position))
        image->fraction = MixedImagePosition::IMAGE_END;
    unsaved = true;
  }

  void jump(std::string_view target) {
    auto anchor = sdk->target(target);
    if (!anchor) {
      notice = "This internal target is unavailable.";
      return;
    }
    remember();
    pendingTextPages = 0;
    pendingReveal = *anchor;
    contents = contents && contentsSidebar;
    notice.clear();
    unsaved = true;
  }

  void back() {
    notice.clear();
    if (fullPageContents()) {
      contents = false;
      return;
    }
    if (history.empty())
      return;
    const auto target = history.back();
    history.pop_back();
    restoreBookmark(target);
  }

  void activateContents() {
    if (tocIndex >= contentsCount())
      return;
    if (comic) {
      remember();
      comicPageBy(static_cast<long long>(contentsPage(tocIndex)) - static_cast<long long>(comicPage));
      contents = contents && contentsSidebar;
    } else
      jump(document->contents[tocIndex].target);
  }

  void activate() {
    if (fullPageContents())
      activateContents();
    else
      followLink = true;
  }

  void cycleAlignment() {
    if (!hasText || textFile)
      return;
    preference.alignment = static_cast<Alignment>((static_cast<int>(preference.alignment) + 1) % 4);
    notice.clear();
    dirty = unsaved = true;
  }

  void toggleImages() {
    if (!hasIllustrations)
      return;
    comicScroll.clear();
    pendingPan = {};
    preference.images = !preference.images;
    notice.clear();
    dirty = unsaved = true;
  }

  /** @return Current public location, including a confirmed externally moved active book. */
  const std::filesystem::path &sourcePath() const {
    return relocatedSource_.empty() ? document->source : relocatedSource_;
  }

  /** @brief Retain the live logical mark when its registered file was moved externally.
   * @param catalogue Persistent catalogue identity. @param id Confirmed publication ID.
   * @param previous Missing previous location. @param candidate Confirmed new location.
   * No document switch occurs; a different active publication is left untouched.
   */
  void retainRelinkedPosition(const std::string &catalogue, std::uint64_t id, const std::filesystem::path &previous,
                              const std::filesystem::path &candidate) {
    std::error_code error;
    const auto active = std::filesystem::weakly_canonical(sourcePath(), error);

    if (error || active != previous ||
        (managedPosition_ && (managedPosition_->catalogue != catalogue || managedPosition_->book.id != id))) {
      return;
    }

    auto managed = managedPosition_.value_or(ManagedBookPosition{});

    managed.catalogue = catalogue;
    managed.book.id = id;
    managed.book.positionAliases.push_back(previous);
    managedPosition_ = std::move(managed);
    relocatedSource_ = candidate;
    unsaved = true;
    // Reuse admission/persistence guards and retain unsaved state for a later I/O retry.
    save();
  }

  void save() {
    if (!document || csv || sourcePath().empty() || !options_.state || positionPersistenceBlocked_ ||
        activePositionRestoreRejected_ || !unsaved)
      return;

    // Metadata can precede viewport admission. Preserve an existing saved mark
    // until the new source and its initial/history seek have been accepted.
    if (textFile && (boundedSourceGeneration != bookGeneration || pendingSourceSeek)) {
      return;
    }

    try {
      const auto store =
        positionStoreFor(*document, activeLoad_,
                         textFile ? std::optional(textFile->requestedEncoding()) : std::optional<TextEncoding>{});

      if (managedPosition_) {
        store.saveManaged(sourcePath(), managedPosition_->catalogue, managedPosition_->book.id, bookmark());
      } else {
        store.save(sourcePath(), bookmark());
      }
      unsaved = false;
    } catch (const ReaderError &error) {
      notice = std::string("Position not saved: ") + error.what();
    }
  }

  std::shared_ptr<const PageSource> comic;
  std::shared_ptr<CsvTableState> csv;
  DelimitedView delimitedView{DelimitedView::TABLE}; ///< Current delimited-file presentation; new opens use TABLE.
  std::optional<ReadingPosition> markdownReturn;     ///< Exact unchanged Reading/Source round-trip mark.
  std::uint64_t markdownReturnByte{};
  std::optional<PortalsDocument> sdk;
  std::optional<TextFileSource> textFile;
  DocumentLanguage boundedLanguage{DocumentLanguage::PLAIN}; ///< Native profile; textFile owns the source.
  const portals::CodeLanguageProfile *boundedCodeProfile{};  ///< Static shared code profile for this source.
  std::shared_ptr<ImageViewportSource> pageSource;
  std::shared_ptr<const Document> document;
  std::uint64_t currentSourceByte{};
  std::optional<std::uint64_t> pendingSourceSeek;
  Node<DocumentView> boundedSourceNode;
  std::uint64_t boundedSourceGeneration{};
  std::size_t comicPage{}, pageRows{1}, tocIndex{}, recentIndex{};
  PageViewSettings comicView;
  PageLayout pageLayout{PageLayout::ONE_PAGE};
  DocumentViewPreferences viewOptions;
  BookStylePreferences bookStyle;
  bool layoutChanged{}, fixedSpreadActive{}, pageBackgroundChanged{};
  RgbColor pageSourceBackground{};
  std::uint8_t effectiveTextColumns{1};
  std::size_t textVisibleRows{1};
  PixelSize comicCell{1, 1};
  std::optional<ImageViewportPlacement> comicPlacement;
  bool comicReady{}, pageChanged{}, settingsChanged{}, resetPagePan{};
  double comicFraction{};
  std::optional<double> pendingComicFraction;
  // Logical progress retained while geometry has no vertical pan range.
  std::optional<double> deferredComicFraction;
  ImageViewportPan pendingPan;
  FixedPageScrollQueue comicScroll;
  ReadingPosition preference;
  ThemeMode themeMode{ThemeMode::AUTO};
  ThemePalette palette{resolveReaderTheme(ThemeMode::AUTO)};
  std::optional<RgbColor> terminalForeground, terminalBackground;
  bool pendingThemeSave{};
  std::optional<MixedAnchor> currentText, pendingReveal;
  std::size_t tableFirstColumn{};
  std::int64_t pendingRows{};
  int pendingTextPages{};
  bool textPageIntentChanged{};
  std::optional<bool> selectLink;
  bool followLink{};
  std::shared_ptr<BookmarkDialogState> bookmarkUi{std::make_shared<BookmarkDialogState>()};
  std::optional<NamedBookmarkRequest> namedBookmarkLookup;
  bool namedBookmarkClosed{};
  std::optional<std::pair<std::uint64_t, BookmarkId>> namedBookmarkJump;
  std::optional<TableBookmarkPosition> pendingTableBookmark;
  std::uint64_t bookGeneration{}, presentation{};
  bool contents{}, contentsSidebar{}, dirty{true}, unsaved{}, recentVisible{};
  bool hasText{}, hasIllustrations{}, hasInternalLinks{}, hasTables{};
  std::vector<RecentBook> recentBooks;
  std::vector<ReadingPosition> history;
  std::string selectedLink, notice, pathDraft, lastSearchQuery, failureDetail;
  std::shared_ptr<OpdsService> opds;
  std::shared_ptr<const OpdsState> opdsState{std::make_shared<OpdsState>()};
  std::string opdsUrlDraft{"https://flibusta.is/opds"}, opdsNameDraft, opdsSearchDraft;
  std::uint64_t opdsAcquisitionSeen{}, opdsEditingId{};
  CatalogueFrame libraryFrame;
  bool opdsVisible{};
  std::shared_ptr<LibraryService> library;
  std::shared_ptr<const LibraryState> libraryState{std::make_shared<LibraryState>()};
  LibraryQuery libraryQuery;
  std::uint64_t libraryQueryGeneration{};
  std::optional<LibraryOpenRequest> libraryOpenRequest;  ///< Latest explicit open, retained across scene resize.
  std::optional<LibraryOpenRequest> resolvedLibraryOpen; ///< Completed open retained until dispatch consumes it.
  std::optional<ManagedBookPosition> resolvedLibraryIdentity;
  std::optional<RelinkSelection> relinkSelection; ///< Owning selection retained while the chooser is open.
  std::uint64_t relinkTicket{};
  std::optional<RelinkSelection> renameSelection, moveSelection;
  std::string renameDraft, renameError;
  bool resumeRename{}, renameSubmit{}, closeRename{};
  std::optional<BookFileMutation> pendingFileMutation, inFlightFileMutation;
  std::optional<FileMutationCompletion> completedFileMutation;
  std::optional<SuspendedBook> suspendedBook;
  std::uint64_t relocationTicket{}, detachedSourceGeneration{};
  bool fileMutationPrepared{}, resumeReadingAfterMutation{};

  /** @brief Check whether durable library mutations are available in this session.
   * @return False for no-state sessions and unavailable position/catalogue storage.
   */
  bool canMutateBookFiles() const {
    return options_.state && !positionPersistenceBlocked_;
  }

  /** @brief Save and release an active source before its explicitly requested file mutation.
   * @param request Owning expected publication/path and destination.
   * @param catalogue Worker-resolved persistent catalogue identity.
   * @return True if this active source was replaced with the welcome document.
   * @throws ReaderError Before release if its accepted position could not be preserved.
   */
  bool suspendBookForMutation(const BookFileMutation &request, const std::string &catalogue) {
    if (sourcePath().empty()) {
      return false;
    }

    std::error_code error;
    const bool active = std::filesystem::equivalent(sourcePath(), request.previous, error);

    if (error) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot verify the active book before moving it: " + error.message());
    }
    if (!active) {
      return false;
    }

    if (activePositionRestoreRejected_) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT,
                        "Position restoration was rejected; repair its state and reopen before moving this book.");
    }

    if (!canMutateBookFiles() || csv ||
        (textFile && (boundedSourceGeneration != bookGeneration || pendingSourceSeek))) {
      throw ReaderError(ErrorCode::IO_ERROR, "The active book is not ready to save its position. Retry after loading.");
    }

    if (managedPosition_ &&
        (managedPosition_->catalogue != catalogue || managedPosition_->book.id != request.book.id)) {
      throw ReaderError(ErrorCode::IO_ERROR, "The active book no longer matches this library selection.");
    }

    if (!loadedFileVersion_ || request.book.locations.empty() ||
        request.book.locations.front().size != loadedFileVersion_->size ||
        request.book.locations.front().modified != loadedFileVersion_->modified) {
      throw ReaderError(ErrorCode::IO_ERROR, "The book or catalogue changed; reopen it before moving it.");
    }

    positionStoreFor(*document, activeLoad_,
                     textFile ? std::optional(textFile->requestedEncoding()) : std::optional<TextEncoding>{})
      .saveManaged(sourcePath(), catalogue, request.book.id, bookmark(), loadedFileVersion_->size,
                   loadedFileVersion_->modified);
    managedPosition_ = ManagedBookPosition{catalogue, request.book};
    unsaved = false;

    SuspendedBook saved;

    saved.encoding = textFile ? textFile->requestedEncoding() : activeLoad_.textEncoding;
    saved.view = delimitedView;
    saved.format = document->format;
    saved.version = *loadedFileVersion_;
    saved.markdownReturn = markdownReturn;
    saved.markdownReturnByte = markdownReturnByte;
    open({});
    saved.emptyGeneration = bookGeneration;
    suspendedBook = std::move(saved);
    detachedSourceGeneration = 0;

    return true;
  }

  /** @brief Restore only the still-current welcome placeholder, never a subsequently opened book.
   * @param request Completed owning file mutation intent.
   * @param catalogue Persistent catalogue identity retained by the worker.
   * @param success True after the catalogue has committed its new location.
   * @return True if the old active document was restored.
   */
  bool resumeMutatedBook(const BookFileMutation &request, const std::string &catalogue, bool success) {
    auto saved = std::exchange(suspendedBook, std::nullopt);

    if (!saved || bookGeneration != saved->emptyGeneration || !sourcePath().empty() || libraryOpenRequest ||
        resolvedLibraryOpen) {
      return false;
    }

    auto managed = ManagedBookPosition{catalogue, request.book};
    const auto path = success ? request.destination : request.previous;

    if (success) {
      managed.book.positionAliases.push_back(request.previous);
    }

    open(path, saved->encoding, saved->view, std::move(managed),
         {.restoringMarkdownSource = saved->format == BookFormat::MARKDOWN && saved->view == DelimitedView::TEXT,
          .recordRecent = false,
          .expectedVersion = saved->version});
    markdownReturn = saved->markdownReturn;
    markdownReturnByte = saved->markdownReturnByte;

    return true;
  }

  /** @brief Update MRU paths after a committed relink without recording an open.
   * @param previous Original missing path. @param candidate Confirmed current file.
   */
  void relocateRecent(const std::filesystem::path &previous, const std::filesystem::path &candidate) {
    if (recentStore_) {
      recentStore_->relocate(previous, candidate);
      recentBooks = recentStore_->load();
    }
  }

  std::string libraryRootDraft;
  std::optional<std::filesystem::path> selectedLibraryRoot;
  std::string selectedLibraryRootDisplay;
  bool resumeBookChooser{}, resumeFolderChooser{};
  std::optional<ui::FileDialogCheckpoint> bookChooserCheckpoint;   ///< Owning resize checkpoint without scene handles.
  std::optional<ui::FileDialogCheckpoint> folderChooserCheckpoint; ///< Pending folder context across scene retirement.
  std::optional<DocumentInfoRequest> resumeDocumentInfo; ///< Inspector values only; no scene handles survive resize.
  bool resumeSettings{};   ///< Pending Settings restoration, consumed only after completed layout.
  bool resumeAppearance{}; ///< Pending Appearance restoration, retained across interrupted scene recreation.
  std::optional<std::filesystem::path> textEncodingCandidate;
  std::optional<TextEncoding> textEncodingSuggestion;
  std::size_t libraryIndex{};
  bool libraryVisible{};
  bool libraryFilterValid{true};
  std::shared_ptr<BookCardService> cards{std::make_shared<BookCardService>()};
  std::shared_ptr<const BookCardState> emptyCardState{std::make_shared<BookCardState>()};
  std::shared_ptr<const BookCardState> cardState{emptyCardState}, preparedCard, coverOwner;
  std::shared_ptr<const OpdsState> cardOriginRemote;
  std::optional<PortalsDocument> cardTextSdk, cardCoverSdk, emptyCardSdk;
  std::uint64_t cardRequest{}, cardOriginLocal{};
  std::size_t cardOriginIndex{};
  std::filesystem::path cardSourcePath; ///< Retained selected location, including unavailable downloaded files.
  std::string cardTextKey, cardCoverError;
  bool cardVisible{}, cardFocusPending{}, cardDirty{}, cardTextRebind{}, cardCoverRebind{};

  void closeCard() {
    if (!cardVisible && !cardRequest)
      return;
    cards->cancel();
    cardVisible = false;
    cardRequest = 0;
    preparedCard.reset();
    cardState = emptyCardState;
    cardDirty = true;
    cardFocusPending = false;
    cardOriginRemote.reset();
    cardOriginLocal = 0;
    cardSourcePath.clear();
  }

  void rebuildCard() {
    if (!cardVisible && emptyCardSdk) {
      cardTextSdk = *emptyCardSdk;
      cardCoverSdk = *emptyCardSdk;
      coverOwner.reset();
      cardTextKey.clear();
      cardCoverError.clear();
      cardTextRebind = cardCoverRebind = true;
      cardDirty = false;
      return;
    }
    auto text = std::make_unique<Document>();
    auto cover = std::make_unique<Document>();
    std::string key;
    const auto add = [&](std::string value, unsigned heading = 0, double spaceBefore = 0) {
      Paragraph paragraph;
      paragraph.heading = heading;
      paragraph.geometry.spaceBefore = spaceBefore;
      paragraph.spans.push_back({.text = std::move(value)});
      key += paragraph.spans.front().text;
      key += '\0';
      text->blocks.emplace_back(std::move(paragraph));
    };
    const auto &metadata = cardState->details.metadata;
    add(metadata.title.empty() ? "Book details" : metadata.title, 1);
    for (const auto &author : metadata.authors)
      add("Author: " + author);
    if (!metadata.series.empty())
      add("Series: " + metadata.series + (metadata.volume.empty() ? "" : " / " + metadata.volume));
    if (!metadata.language.empty())
      add("Language: " + metadata.language);
    std::string formats;
    for (const auto &format : cardState->formats)
      formats += (formats.empty() ? "" : ", ") + format;
    add("Formats: " + (formats.empty() ? "No supported direct format advertised" : formats));
    for (const auto &identifier : metadata.identifiers)
      add((identifier.scheme.empty() ? "Identifier" : identifier.scheme) + ": " + identifier.value);
    add("Description", 2, 1);
    if (cardState->details.description.empty())
      add(cardState->busy ? "Reading book details..." : "No description available.");
    else {
      std::istringstream paragraphs(cardState->details.description);
      for (std::string paragraph; std::getline(paragraphs, paragraph);)
        if (!paragraph.empty())
          add(std::move(paragraph));
    }

    if (!cardTextSdk || key != cardTextKey) {
      auto source = PortalsDocument::create(std::move(text), budget_, raster_);
      if (!source)
        throw ReaderError(ErrorCode::IO_ERROR,
                          std::format("Could not admit book details (source error {}, bytes {}, consumers {}/{}).",
                                      static_cast<int>(source.error()), budget_->usage().bytes,
                                      budget_->usage().consumers, budget_->options().maxConsumers));
      cardTextSdk = std::move(*source);
      cardTextKey = std::move(key);
      cardTextRebind = true;
    }
    if (!cardCoverSdk || (coverOwner ? &*coverOwner->details.cover : nullptr) !=
                           (cardState->details.cover ? &*cardState->details.cover : nullptr)) {
      cardCoverError.clear();
      if (!cardState->details.cover && emptyCardSdk) {
        cardCoverSdk = *emptyCardSdk;
        coverOwner.reset();
      } else {
        try {
          if (cardState->details.cover) {
            cover->resources.emplace("cover", *cardState->details.cover);
            cover->blocks.emplace_back(ImageBlock{"cover", "Cover unavailable."});
          }
          auto source = PortalsDocument::create(std::move(cover), budget_, raster_);
          if (!source)
            throw ReaderError(ErrorCode::IO_ERROR, "Cover preview exceeds the current resource budget.");
          cardCoverSdk = std::move(*source);
          coverOwner = cardState->details.cover ? cardState : nullptr;
        } catch (const std::exception &) {
          if (!emptyCardSdk)
            throw;
          cardCoverSdk = *emptyCardSdk;
          coverOwner.reset();
          cardCoverError = "Cover preview unavailable within the current resource budget.";
        }
      }
      if (!emptyCardSdk)
        emptyCardSdk = *cardCoverSdk;
      cardCoverRebind = true;
    }
    cardDirty = false;
  }

  /** @return Whether the selected publication can supply a card in the current catalogue snapshot. */
  bool bookDetailsAvailable() const {
    if (!opdsVisible)
      return !libraryState->page->books.empty();

    const auto &remote = *opdsState;
    if (remote.manager || remote.busy || libraryIndex >= remote.rows.size() || !remote.feed)
      return false;

    const auto &row = remote.rows[libraryIndex];
    return row.entry < remote.feed->entries.size() &&
           std::ranges::any_of(remote.feed->entries[row.entry].links, isOpdsAcquisition);
  }

  /** @brief Match Save operations independently of page revisions, which failures do not advance.
   * @param state Owning worker publication being delivered on the UI thread.
   * @return True only when this terminal success closes the current editor request.
   */
  bool completeCatalogueSave(const OpdsState &state) {
    if (!catalogueSavePending || state.busy || state.saveTicket != catalogueSaveTicket)
      return false;

    catalogueSavePending = false;
    if (!state.manager || !state.error.empty() || !state.savedCatalogueId)
      return false;

    catalogueEditor = false;
    return true;
  }

  int libraryPageIntent{};
  std::string commandsHint{"F2"}, followHint{"Enter"}, libraryHint{"F1"}, detailsHint{"Alt+I"};
  bool resumeSearch{}, commandSidebar{}, compactCommands{};
  bool pathEditor{}, folderControls{}, catalogueEditor{}, catalogueSavePending{};
  std::uint64_t catalogueSaveTicket{};
  std::optional<ReadingPosition> searchOrigin;
  bool searchOriginContents{};
  std::string boundedLastSearchQuery;
  bool resumeBoundedSearch{};
  std::optional<ReadingPosition> boundedSearchOrigin;
  bool boundedSearchOriginContents{};
  bool unavailableImagesWarned{};
  enum class ResumeFocus {
    BOOK,
    PATH,
    MENU,
    CONTENTS,
    RECENT,
    SEARCH
  };
  ResumeFocus resumeFocus{ResumeFocus::BOOK};
  FindMatch searchMatch;
  bool pendingSearchJump{};

  void saveThemePreference() {
    if (!pendingThemeSave) {
      return;
    }

    pendingThemeSave = false;

    if (preferencesStore_) {
      try {
        preferencesStore_->save(themeMode);
      } catch (const ReaderError &error) {
        notice = "Theme changed, but preference was not saved: " + std::string(error.what());
      }
    }
  }

private:
  /** @brief Match the attempted saved record to the still-active view before a fallible restore.
   * @param attempted Profile-specific position store selected for the candidate document.
   * @param source Canonical candidate source for a path-based, unmanaged record.
   * @param managed Candidate stable catalogue/publication identity, absent for path-based storage.
   * @return True only for this active profile and stored identity; another book/profile cannot block its saves.
   * Managed record names follow catalogue and publication rather than the current file location.
   */
  bool matchesActivePositionRecord(const PositionStore &attempted, const std::filesystem::path &source,
                                   const std::optional<ManagedBookPosition> &managed) const {
    if (!document || sourcePath().empty()) {
      return false;
    }

    const auto active = positionStoreFor(
      *document, activeLoad_, textFile ? std::optional(textFile->requestedEncoding()) : std::optional<TextEncoding>{});

    if (active.directory() != attempted.directory()) {
      return false;
    }

    if (managedPosition_ || managed) {
      return managedPosition_ && managed && managedPosition_->catalogue == managed->catalogue &&
             managedPosition_->book.id == managed->book.id;
    }

    std::error_code error;
    const auto activeSource = std::filesystem::canonical(sourcePath(), error);

    if (error)
      return false;

    const auto attemptedSource = std::filesystem::canonical(source, error);

    // Match PositionStore's canonical path key, not physical-file equivalence:
    // distinct hardlink paths intentionally keep distinct position records.
    return !error && activeSource.generic_u8string() == attemptedSource.generic_u8string();
  }

  PositionStore positionStoreFor(const Document &book, const LoadOptions &load,
                                 std::optional<TextEncoding> boundedRequested = {}) const {
    auto directory = store_->directory();
    if (boundedRequested) {
      directory /=
        std::format("bounded-v1-{}-{}", static_cast<unsigned>(book.format), static_cast<unsigned>(*boundedRequested));
    } else if (book.format == BookFormat::HTML)
      directory /= "html-v1-" + std::to_string(static_cast<unsigned>(load.textEncoding));
    else if (book.format == BookFormat::MARKDOWN)
      directory /= "markdown-v1-" + std::to_string(static_cast<unsigned>(load.textEncoding));
    else if (book.format == BookFormat::SOURCE)
      directory /= "source-v1-" + std::to_string(static_cast<unsigned>(load.textEncoding));
    else if (book.format == BookFormat::TEXT) {
      const auto mode = book.textLayout                   ? book.textLayout->mode
                        : load.textMode == TextMode::AUTO ? TextMode::LITERAL
                                                          : load.textMode;

      directory /= std::format("text-v1-{}-{}", static_cast<unsigned>(load.textEncoding), static_cast<unsigned>(mode));
    }
    return PositionStore(std::move(directory));
  }

  Limits pageLimits() const {
    Limits limits;
    limits.maxImageBytes = options_.pageMiB * 1024 * 1024;
    return limits;
  }

  ImageViewportSourceOptions tileLimits() const {
    ImageViewportSourceOptions limits;
    limits.maxTileExtent = {65535, 65535};
    limits.maxTilePixels = Limits{}.maxImagePixels;
    limits.maxTileBytes = Limits{}.maxImagePixels * 3;
    return limits;
  }

  std::shared_ptr<SourceBudget> budget_;
  std::shared_ptr<SourceBudget> decodedBudget_;
  std::shared_ptr<RasterContext> raster_;
  ReaderOptions options_;
  LoadOptions activeLoad_;
  std::optional<BookFileVersion> loadedFileVersion_;
  std::optional<BookFileVersion> loadedBookmarkVersion_;
  std::optional<BookmarkStore> namedBookmarkStore_;
  std::optional<BookmarkBook> namedBookmarkContext_;
  bool positionPersistenceBlocked_{};
  bool activePositionRestoreRejected_{}; ///< Write barrier for this view after rejection of its exact saved record.
  std::string initialIdentityWarning_;
  std::filesystem::path relocatedSource_;
  std::optional<ManagedBookPosition> managedPosition_;
  std::optional<PositionStore> store_;
  std::optional<RecentStore> recentStore_;
  std::optional<ThemePreferenceStore> preferencesStore_;
  std::optional<PageLayoutPreferenceStore> layoutStore_;
  std::optional<DocumentViewPreferenceStore> viewStore_;
  std::optional<BookStylePreferenceStore> bookStyleStore_;
};

struct PaintRun {
  CellPoint origin;
  GraphemeText text;
  CellStyle style;
};

// Observing facade keeps chrome independent of the currently active SDK viewport type.
class ReaderPane {
public:
  explicit ReaderPane(std::shared_ptr<ReadingModel> model) : model_(std::move(model)) {
  }

  Node<Widget> node() const {
    if (model_->csv && csv)
      return csv->body.node();

    if (model_->textFile)
      return Node<Widget>{bounded.node()};
    return model_->comic && model_->preference.images ? Node<Widget>{image.node()} : Node<Widget>{text.node()};
  }

  std::expected<void, ManagedError> focus() const {
    if (model_->csv && csv)
      return csv->focus();

    if (model_->textFile)
      return bounded.focus();
    return model_->comic && model_->preference.images ? image.focus() : text.focus();
  }

  ui::Ref<MixedDocumentView> text;
  ui::Ref<DocumentView> bounded;
  ui::Ref<ImageViewport> image;
  ui::Ref<ReadingDivider> divider;
  ui::Ref<Column> body;
  ui::Ref<Label> status;
  std::shared_ptr<CsvTableController> csv;

private:
  std::shared_ptr<ReadingModel> model_;
};

bool admitBoundedAdmission(ReadingModel &model, const std::expected<void, ManagedError> &result, const char *message) {
  if (result)
    return true;
  if (bounded_ui::wouldBlock(result.error())) {
    model.notice.assign(bounded_ui::BUSY_NOTICE);
    return false;
  }
  throw ReaderError(ErrorCode::IO_ERROR, message);
}

// A new book may publish metadata before the native viewport admits its source.
// Never route a later input to the previous book's still-bound native owner.
bool boundedBindingReady(ReadingModel &model, const ui::Ref<DocumentView> &view) {
  if (model.boundedSourceGeneration == model.bookGeneration && model.boundedSourceNode == view.node()) {
    return true;
  }

  model.notice.assign(bounded_ui::BUSY_NOTICE);

  return false;
}

bool boundedSeek(ReadingModel &model, const ui::Ref<DocumentView> &view, std::uint64_t offset) {
  if (!boundedBindingReady(model, view)) {
    return false;
  }

  const auto result = view.seekByte(offset);

  if (!admitBoundedAdmission(model, result, "Could not seek the bounded text.")) {
    return false;
  }

  model.pendingSourceSeek.reset();
  model.currentSourceByte = offset;
  model.unsaved = true;
  model.notice.clear();

  return true;
}

// Drain the one deferred initial/history mark before admitting a newer relative
// command. If the second admission fails, the accepted seek remains accepted.
bool flushBoundedRestore(ReadingModel &model, const ui::Ref<DocumentView> &view) {
  if (!boundedBindingReady(model, view)) {
    return false;
  }

  return !model.pendingSourceSeek || boundedSeek(model, view, *model.pendingSourceSeek);
}

bool boundedMove(ReadingModel &model, const ui::Ref<DocumentView> &view, std::int64_t rows) {
  if (!flushBoundedRestore(model, view)) {
    return false;
  }

  const auto result = view.scrollRows(rows);

  if (!admitBoundedAdmission(model, result, "Could not scroll the bounded text.")) {
    return false;
  }

  model.notice.clear();

  return true;
}

bool boundedPage(ReadingModel &model, const ui::Ref<DocumentView> &view, std::int64_t pages) {
  if (!flushBoundedRestore(model, view)) {
    return false;
  }

  const auto result = view.scrollPages(pages);

  if (!admitBoundedAdmission(model, result, "Could not advance the bounded text page.")) {
    return false;
  }

  model.notice.clear();

  return true;
}

bool boundedEdge(ReadingModel &model, const ui::Ref<DocumentView> &view, bool end) {
  if (!boundedBindingReady(model, view)) {
    return false;
  }

  const auto result = end ? view.goEnd() : view.goHome();

  if (!admitBoundedAdmission(model, result, "Could not move to the bounded text boundary.")) {
    return false;
  }

  // A newer accepted absolute intent supersedes the older deferred mark.
  model.pendingSourceSeek.reset();
  model.notice.clear();

  return true;
}

bool boundedSetColumns(ReadingModel &model, const ui::Ref<DocumentView> &view, std::uint8_t count) {
  const auto result = view.setColumns(count);

  if (!admitBoundedAdmission(model, result, "Could not change bounded text columns.")) {
    return false;
  }

  if (model.notice == bounded_ui::BUSY_NOTICE) {
    model.notice.clear();
  }

  return true;
}

enum class ContentsInput {
  IGNORED,
  CHANGED,
  RETURN_TO_BOOK,
  OPEN_RECENT,
  OPEN_LIBRARY,
  BOOK_DETAILS
};

// Only the visible viewport is retained; a large contents list creates no actions.
class ContentsPane final : public SizedWidget {
public:
  explicit ContentsPane(std::shared_ptr<ReadingModel> model, bool recent = false, bool library = false)
      : SizedWidget(DEFAULT_VIEWPORT_POLICY), recent_(recent), library_(library), model_(std::move(model)) {
  }

  std::expected<CellSize, TreeError> measure(CellSize available) override {
    return available.normalized();
  }

  std::expected<void, TreeError> arrange(CellRect area) override {
    bounds_ = rect({}, area.size());

    return {};
  }

  void prepare(const NodeGeometry &geometry, WidthPolicy policy) {
    runs_.clear();
    preparedRows_.clear();
    catalogueFrame_.prepare(model_->bookGeneration, model_->opdsVisible, model_->opdsState->revision,
                            model_->libraryState->page);
    selected_ = {};
    visible_ = geometry.valid ? geometry.surface.intersection(geometry.clip) : CellRect{};
    background_ = computedStyle() ? computedStyle()->normal : paperStyle(model_->palette);
    selectedStyle_ = navigationSelectionStyle(model_->palette);

    if (generation_ != model_->bookGeneration) {
      generation_ = model_->bookGeneration;
      first_ = 0;
      wheel_ = 0;
    }

    if (visible_.empty()) {
      rows_ = 0;

      return;
    }

    const auto size = visible_.size();
    const auto total = count();
    const CellPoint origin{visible_.origin().x - geometry.surface.origin().x,
                           visible_.origin().y - geometry.surface.origin().y};
    const auto add = [&](CellPoint point, std::string_view bytes, CellStyle style, int columns, bool ellipsis = false) {
      if (columns <= 0) {
        return;
      }

      auto text = GraphemeText::from(sanitizeText(bytes), policy);

      if (!text) {
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid contents text.");
      }

      auto prefix = text->clipPrefix(columns);
      std::string clippedBytes(text->bytes().substr(0, prefix.byte_end));

      if (ellipsis && prefix.byte_end < text->bytes().size()) {
        const auto marker = GraphemeText::from("…", policy);

        if (!marker) {
          throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid clipping marker.");
        }

        if (marker->measure() <= columns) {
          prefix = text->clipPrefix(columns - marker->measure());
          clippedBytes = std::string(text->bytes().substr(0, prefix.byte_end)) + "…";
        }
      }

      auto clipped = GraphemeText::from(clippedBytes, policy);

      if (!clipped) {
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid clipped contents text.");
      }

      runs_.push_back({point, std::move(*clipped), style});
    };

    const int contentLines = std::max(0, size.height - 1);
    const auto itemHeight = [&](std::size_t index) {
      return std::min(publication(index) ? PUBLICATION_LINES : 1, contentLines);
    };

    if (total != 0) {
      selection() = std::min(selection(), total - 1);
      first_ = std::min(first_, selection());

      // Walk only the rows needed for one viewport, including mixed OPDS folders/books.
      // Selection and page movement count publications; drawing and mouse input count cells.
      int occupied = 0;

      for (auto index = selection(); contentLines > 0; --index) {
        occupied += itemHeight(index);

        if (occupied > contentLines) {
          first_ = index + 1;
          break;
        }

        if (index == first_) {
          break;
        }
      }
    } else {
      first_ = 0;
    }

    if (library_)
      model_->libraryFrame.prepare(model_->bookGeneration, model_->opdsVisible, model_->opdsState->revision,
                                   model_->libraryState->page, selection());

    int line = 0;

    for (auto index = first_; index < total && line < contentLines; ++index) {
      const auto height = itemHeight(index);

      if (height > contentLines - line) {
        break;
      }

      preparedRows_.push_back({index, line, height});
      const auto *metadata = publication(index);
      std::string compositeTitle;
      std::string_view title;
      unsigned depth{};

      if (metadata) {
        if (!model_->opdsVisible) {
          const auto &book = model_->libraryState->page->books[index];
          const bool available = std::ranges::any_of(book.locations, &LibraryLocation::available);
          compositeTitle = available ? "" : "[missing] ";
        }

        compositeTitle += metadata->title;
        title = compositeTitle;
      } else if (library_ && model_->opdsVisible) {
        const auto &remote = model_->opdsState->rows[index];
        compositeTitle = remote.title;

        if (remote.kind == OpdsRow::Kind::CATALOGUE)
          compositeTitle += " | " + remote.url;

        title = compositeTitle;
      } else if (recent_) {
        const auto &entry = model_->recentBooks[index];
        const auto bytes = entry.path.generic_u8string();
        compositeTitle = entry.title + " | " + std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        title = compositeTitle;
      } else if (model_->comic) {
        compositeTitle = model_->pageContentsTitle(index);
        depth = model_->pageContentsDepth(index);
        title = compositeTitle;
      } else {
        const auto &entry = model_->document->contents[index];
        title = entry.title;
        depth = entry.depth;
      }

      const auto indent = std::min(static_cast<int>(std::min(depth, MAX_CONTENTS_DEPTH)) * 2, size.width / 2);
      const CellPoint point{origin.x + indent, origin.y + line};
      const bool selected = index == selection();
      const auto style = selected ? selectedStyle_ : background_;
      const auto textColumns = size.width - indent - 2;

      if (selected) {
        selected_ = rect({origin.x, point.y}, {size.width, height});
      }

      add({origin.x, point.y}, selected ? ">" : " ", style, 1);
      add({point.x + 2, point.y}, title, style, textColumns, metadata != nullptr);

      if (metadata && height == PUBLICATION_LINES) {
        const auto formats = publicationFormats(index);
        const auto measuredFormats = GraphemeText::from(sanitizeText(formats), policy);

        if (!measuredFormats) {
          throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid publication formats.");
        }

        const auto formatColumns = std::min(std::max(0, textColumns), measuredFormats->measure());
        const auto authorColumns = std::max(0, textColumns - formatColumns - METADATA_GAP);
        const CellPoint details{point.x + 2, point.y + 1};

        if (!metadata->authors.empty()) {
          add(details, metadata->authors.front(), style, authorColumns, true);
        }

        auto formatStyle = style;

        if (!selected) {
          formatStyle.foreground = model_->palette.accent;
        }

        add({details.x + textColumns - formatColumns, details.y}, formats, formatStyle, formatColumns, true);
      }

      line += height;
    }

    rows_ = preparedRows_.size();

    if (recent_ && total == 0) {
      add(origin, "No recent books. " + model_->commandsHint + " commands; Esc back.", background_, size.width);
    }

    if (library_ && model_->opdsVisible && total == 0) {
      add(origin,
          model_->opdsState->manager ? "No catalogues yet. Choose New to add a name and URL."
                                     : "No books here. Try Search books or return to Catalogues.",
          background_, size.width);
    }
    if (library_ && !model_->opdsVisible && total == 0) {
      add(origin,
          model_->libraryState->downloadedOnly != model_->libraryQuery.downloadedOnly ? "Loading library..."
          : model_->libraryQuery.downloadedOnly
            ? (model_->libraryQuery.text.empty() ? "No downloads yet. Browse OPDS." : "No matches. Change Search.")
          : model_->libraryQuery.text.empty() ? "No books. Use Folders to add a folder."
                                              : "No matches. Change Search or choose Folders.",
          background_, size.width);
    }

    std::string libraryFooter;
    if (library_) {
      const auto position = !total                ? 0
                            : model_->opdsVisible ? selection() + 1
                                                  : model_->libraryQuery.offset + selection() + 1;
      const auto count = model_->opdsVisible ? total
                         : model_->libraryState->downloadedOnly != model_->libraryQuery.downloadedOnly
                           ? 0
                           : model_->libraryState->page->total;
      const auto name = model_->opdsVisible ? "OPDS" : model_->libraryQuery.downloadedOnly ? "Downloads" : "Library";
      libraryFooter = std::format("{} {}/{}", name, position, count);
      if (total) {
        const auto verb = !model_->opdsVisible         ? "open"
                          : model_->opdsState->manager ? "open catalogue"
                                                       : "browse / choose";
        libraryFooter += std::format(" | {} {}", model_->followHint, verb);
      }
      if (model_->bookDetailsAvailable())
        libraryFooter += std::format(" | {} details", model_->detailsHint);
      libraryFooter += std::format(" | {} back", model_->libraryHint);
    }

    auto footerStyle = background_;

    footerStyle.foreground = model_->palette.accent;
    add({origin.x, origin.y + size.height - 1},
        library_ ? libraryFooter
        : (recent_ && !model_->notice.empty())
          ? model_->notice
          : std::format("{}/{} | {} {} | {} menu", total ? selection() + 1 : 0, total, model_->followHint,
                        recent_ ? "open" : "read", model_->commandsHint),
        footerStyle, size.width);
  }

  std::expected<void, TreeError> paint(PaintContext &context) override {
    const RenderCommand background = FillCommand{bounds_, bounds_, background_};

    if (auto result = context.submit(std::span(&background, 1)); !result) {
      return result;
    }

    if (!selected_.empty()) {
      const RenderCommand selected = FillCommand{selected_, bounds_, selectedStyle_};

      if (auto result = context.submit(std::span(&selected, 1)); !result) {
        return result;
      }
    }

    for (const auto &run : runs_) {
      const RenderCommand text = TextCommand{run.origin, run.text, bounds_, run.style};

      if (auto result = context.submit(std::span(&text, 1)); !result) {
        return result;
      }
    }

    return {};
  }

  ContentsInput event(const RoutedEvent &event) {
    if (library_ && !catalogueFrame_.accepts(model_->bookGeneration, model_->opdsVisible, model_->opdsState->revision,
                                             model_->opdsState->busy, model_->libraryState->page))
      return ContentsInput::IGNORED;
    // Prepared coordinates/rows belong to exactly one owning book generation.
    if (generation_ != model_->bookGeneration || (library_  ? !model_->libraryVisible
                                                  : recent_ ? !model_->recentVisible
                                                            : !model_->contents)) {
      return ContentsInput::IGNORED;
    }

    if (const auto *action = std::get_if<ActionEvent>(&event)) {
      if (action->keyAction == KeyAction::RELEASE) {
        return ContentsInput::IGNORED;
      }

      switch (action->action) {
      case Action::MOVE_UP:
        move(-1);

        return ContentsInput::CHANGED;
      case Action::MOVE_DOWN:
        move(1);

        return ContentsInput::CHANGED;
      case Action::MOVE_HOME:
        selection() = 0;

        return ContentsInput::CHANGED;
      case Action::MOVE_END:
        selection() = count() ? count() - 1 : 0;

        return ContentsInput::CHANGED;
      case Action::ACTIVATE:
        if (library_)
          return count() ? ContentsInput::OPEN_LIBRARY : ContentsInput::CHANGED;

        if (recent_) {
          return count() ? ContentsInput::OPEN_RECENT : ContentsInput::CHANGED;
        }

        model_->activateContents();

        return ContentsInput::RETURN_TO_BOOK;
      case Action::CANCEL:
        if (library_) {
          model_->libraryVisible = false;
        } else if (recent_) {
          model_->recentVisible = false;
        } else {
          model_->dismissContents();
        }

        return ContentsInput::RETURN_TO_BOOK;
      default:
        return ContentsInput::IGNORED;
      }
    }

    if (const auto *key = std::get_if<KeyEvent>(&event);
        key && key->action != KeyAction::RELEASE && !key->modifiers.alt && !key->modifiers.control) {
      if (key->key == InputKey::PAGE_UP || key->key == InputKey::PAGE_DOWN) {
        const auto page = static_cast<long long>(std::max<std::size_t>(1, rows_));

        move(key->key == InputKey::PAGE_UP ? -page : page);

        return ContentsInput::CHANGED;
      }
    }

    if (const auto *mouse = std::get_if<MouseInputEvent>(&event);
        mouse && visible_.contains({mouse->column, mouse->row})) {
      if (mouse->action == MouseAction::SCROLL &&
          (mouse->button == MouseButton::WHEEL_UP || mouse->button == MouseButton::WHEEL_DOWN)) {
        wheel_ += (mouse->button == MouseButton::WHEEL_UP ? -1 : 1) * mouse->wheelDelta * TEXT_WHEEL_LINES;

        const auto limit = static_cast<double>(count());
        const auto amount = static_cast<long long>(std::clamp(wheel_, -limit, limit));

        wheel_ -= static_cast<double>(amount);
        move(amount);

        return ContentsInput::CHANGED;
      }

      if (mouse->action == MouseAction::PRESS &&
          (mouse->button == MouseButton::LEFT || (library_ && mouse->button == MouseButton::RIGHT))) {
        const auto row = static_cast<std::size_t>(mouse->row - visible_.origin().y);

        const auto hit = std::ranges::find_if(preparedRows_, [&](const PreparedRow &item) {
          return row >= static_cast<std::size_t>(item.line) && row < static_cast<std::size_t>(item.line + item.height);
        });

        if (hit != preparedRows_.end()) {
          selection() = hit->index;

          if (mouse->button == MouseButton::RIGHT)
            return ContentsInput::BOOK_DETAILS;

          if (library_ && model_->opdsVisible && model_->opdsState->manager)
            return ContentsInput::CHANGED;

          if (library_)
            return count() ? ContentsInput::OPEN_LIBRARY : ContentsInput::CHANGED;

          if (recent_) {
            return count() ? ContentsInput::OPEN_RECENT : ContentsInput::CHANGED;
          }

          model_->activateContents();

          return ContentsInput::RETURN_TO_BOOK;
        }
      }
    }

    return ContentsInput::IGNORED;
  }

private:
  static constexpr int PUBLICATION_LINES = 2;
  static constexpr int METADATA_GAP = 1;

  struct PreparedRow {
    std::size_t index{};
    int line{}, height{};
  };

  // Borrow only from the current owning UI snapshot during synchronous preparation.
  const BookMetadata *publication(std::size_t index) const {
    if (!library_) {
      return nullptr;
    }

    if (!model_->opdsVisible) {
      return &model_->libraryState->page->books[index].metadata;
    }

    const auto &remote = *model_->opdsState;
    const auto &row = remote.rows[index];

    if (row.kind != OpdsRow::Kind::ENTRY || !remote.feed || row.entry >= remote.feed->entries.size()) {
      return nullptr;
    }

    const auto &entry = remote.feed->entries[row.entry];
    return std::ranges::any_of(entry.links, isOpdsAcquisition) ? &entry.metadata : nullptr;
  }

  std::string publicationFormats(std::size_t index) const {
    if (!model_->opdsVisible) {
      return model_->libraryState->page->books[index].metadata.format;
    }

    const auto &remote = *model_->opdsState;
    const auto &entry = remote.feed->entries[remote.rows[index].entry];
    std::vector<std::string> formats;
    std::string result;

    for (const auto &link : entry.links) {
      if (!isOpdsAcquisition(link)) {
        continue;
      }

      auto format = opdsFormatExtension(link.type);

      if (!format.empty()) {
        format.erase(0, 1);
      }

      for (auto &character : format) {
        if (character >= 'a' && character <= 'z') {
          character -= 'a' - 'A';
        }
      }

      if (std::ranges::find(formats, format) != formats.end()) {
        continue;
      }

      result += (result.empty() ? "" : ", ") + format;
      formats.push_back(std::move(format));
    }

    return result;
  }

  std::size_t &selection() {
    return library_ ? model_->libraryIndex : recent_ ? model_->recentIndex : model_->tocIndex;
  }

  std::size_t count() const {
    return library_ && model_->opdsVisible ? model_->opdsState->rows.size()
           : library_ && model_->libraryState->downloadedOnly != model_->libraryQuery.downloadedOnly ? 0
           : library_ ? model_->libraryState->page->books.size()
           : recent_  ? model_->recentBooks.size()
                      : model_->contentsCount();
  }

  void move(long long amount) {
    if (count()) {
      selection() = static_cast<std::size_t>(
        std::clamp<long long>(static_cast<long long>(selection()) + amount, 0, static_cast<long long>(count() - 1)));
    }
  }

  bool recent_{};
  bool library_{};
  CatalogueFrame catalogueFrame_;
  std::shared_ptr<ReadingModel> model_;
  CellRect bounds_, visible_, selected_;
  CellStyle background_{}, selectedStyle_{};
  std::vector<PaintRun> runs_;
  std::vector<PreparedRow> preparedRows_;
  std::size_t first_{}, rows_{};
  std::uint64_t generation_{};
  double wheel_{};
};

/** @brief Noninteractive, width-aware OPDS diagnostic; server bodies and URLs are never rendered. */
class OpdsMessage final : public SizedWidget {
public:
  /** @param model Owning UI-thread model; only its current diagnostic and palette are observed. */
  explicit OpdsMessage(std::shared_ptr<ReadingModel> model) : model_(std::move(model)) {
  }

  /** @param available Offered terminal cells. @return Width and complete wrapped diagnostic height. */
  std::expected<CellSize, TreeError> measure(CellSize available) override {
    rows_.clear();

    if (available.width <= 0) {
      return CellSize{};
    }

    auto bytes = sanitizeText(model_->opdsState->error);
    std::string_view remaining(bytes);

    while (!remaining.empty()) {
      auto text = GraphemeText::from(remaining);

      if (!text) {
        return std::unexpected(TreeError::INVALID_ARGUMENT);
      }

      auto count = text->clipPrefix(available.width).byte_end;
      const bool placeholder = count == 0;

      if (placeholder) {
        // A two-cell cluster in a one-cell viewport must still make progress.
        count = text->graphemes().front().byte_end;
      } else if (count < remaining.size()) {
        const auto space = remaining.substr(0, count).find_last_of(' ');

        if (space != std::string_view::npos && space != 0) {
          count = space;
        }
      }

      auto row = GraphemeText::from(placeholder ? std::string_view("?") : remaining.substr(0, count));

      if (!row) {
        return std::unexpected(TreeError::INVALID_ARGUMENT);
      }

      rows_.push_back(std::move(*row));
      remaining.remove_prefix(count);

      while (!remaining.empty() && remaining.front() == ' ') {
        remaining.remove_prefix(1);
      }
    }

    return CellSize{available.width, static_cast<int>(rows_.size())};
  }

  /** @param area Parent allocation. @return Success after retaining local clipping geometry. */
  std::expected<void, TreeError> arrange(CellRect area) override {
    bounds_ = rect({}, area.size());

    return {};
  }

  /** @param context Synchronous frame sink. @return First unchanged sink error, or success. */
  std::expected<void, TreeError> paint(PaintContext &context) override {
    const auto style = computedStyle() ? computedStyle()->normal : paperStyle(model_->palette);
    const RenderCommand background = FillCommand{bounds_, bounds_, style};

    if (auto result = context.submit(std::span(&background, 1)); !result) {
      return result;
    }

    for (std::size_t i = 0; i < rows_.size(); ++i) {
      const RenderCommand text = TextCommand{{0, static_cast<int>(i)}, rows_[i], bounds_, style};

      if (auto result = context.submit(std::span(&text, 1)); !result) {
        return result;
      }
    }

    return {};
  }

private:
  std::shared_ptr<ReadingModel> model_;
  std::vector<GraphemeText> rows_;
  CellRect bounds_;
};

// One command catalog serves a desktop sidebar and a full-width compact view.
class ReaderChrome {
public:
  explicit ReaderChrome(std::shared_ptr<ReadingModel> model) : pane(model), model_(std::move(model)) {
    sidebar = model_->commandSidebar;
    compactCommands = model_->compactCommands;
    const auto current = [weak = std::weak_ptr(model_)] {
      auto owner = weak.lock();

      if (!owner)
        throw ReaderError(ErrorCode::IO_ERROR, "Book is no longer available.");

      return owner;
    };
    bookmarks = std::make_shared<BookmarkDialogController>(
      model_->bookmarkUi, BookmarkDialogCallbacks{.load =
                                                    [current] {
                                                      return current()->listNamedBookmarks();
                                                    },
                                                  .add =
                                                    [current] {
                                                      return current()->addNamedBookmark();
                                                    },
                                                  .jump =
                                                    [current](BookmarkId id) {
                                                      const auto owner = current();

                                                      if (owner->bookmarkUi->bookGeneration != owner->bookGeneration)
                                                        throw ReaderError(ErrorCode::IO_ERROR,
                                                                          "Book changed; reopen Bookmarks.");
                                                      owner->namedBookmarkJump = std::pair(owner->bookGeneration, id);
                                                    },
                                                  .rename =
                                                    [current](BookmarkId id, const std::string &title) {
                                                      current()->renameNamedBookmark(id, title);
                                                    },
                                                  .erase =
                                                    [current](BookmarkId id) {
                                                      current()->eraseNamedBookmark(id);
                                                    },
                                                  .closed =
                                                    [weak = std::weak_ptr(model_)] {
                                                      if (auto owner = weak.lock())
                                                        owner->namedBookmarkClosed = true;
                                                    }});
  }

  std::shared_ptr<BookmarkDialogController> bookmarks;
  ui::Ref<portals::Row> pathEntry;
  ui::Ref<Label> bookHeading;
  ui::Ref<Column> folderPanel, catalogueForm;
  ui::Ref<Border> readingFrame;
  ui::Ref<Column> commandContainer;
  ui::Ref<Border> contentsFrame;
  ui::Ref<ContentsPane> contentsPane;
  ui::Ref<ContentsPane> recentPane;
  ui::Ref<Border> recentFrame;
  ui::Ref<portals::Row> mainBody;
  ui::Ref<Column> libraryContainer;
  ui::Ref<Column> cardContainer;
  ui::Ref<MixedDocumentView> cardText, cardCover;
  ui::Ref<Label> cardStatus;
  ui::Ref<ContentsPane> libraryPane;
  ui::Ref<LineEdit> libraryFilter, libraryRoot;
  ui::Ref<Label> libraryStatus;
  ui::Ref<Column> localLibraryControls, downloadControls, opdsControls, opdsManagerControls, opdsBrowseControls;
  ui::Ref<portals::Row> localFolderActions;
  ui::Ref<LineEdit> opdsUrl, opdsName, opdsSearch;
  ui::Ref<Column> opdsErrorPanel;
  ui::Ref<OpdsMessage> opdsErrorMessage;
  ui::Ref<Button> opdsHomeButton, opdsBackButton, opdsLocalButton, opdsPreviousButton, opdsNextButton,
    opdsDetailsButton, opdsCancelButton, opdsFindButton, opdsRetryButton;
  ui::Ref<Button> catalogueOpenButton, catalogueNewButton, catalogueEditButton, catalogueRemoveButton,
    catalogueLocalButton, catalogueCancelButton, catalogueSaveButton, catalogueConnectButton, catalogueCloseButton;
  std::string opdsErrorSeen;

  /** @param app Current UI application. @param reverse Walk eligible OPDS controls backward.
   * @return Whether focus was handled, or the first non-eligibility routing error.
   */
  std::expected<bool, TreeError> moveOpdsFocus(Application &app, bool reverse) {
    const Node<Widget> order[]{catalogueOpenButton.node(),
                               catalogueNewButton.node(),
                               catalogueEditButton.node(),
                               catalogueRemoveButton.node(),
                               catalogueLocalButton.node(),
                               catalogueCancelButton.node(),
                               opdsName.node(),
                               opdsUrl.node(),
                               catalogueSaveButton.node(),
                               catalogueConnectButton.node(),
                               catalogueCloseButton.node(),
                               opdsHomeButton.node(),
                               opdsBackButton.node(),
                               opdsLocalButton.node(),
                               opdsPreviousButton.node(),
                               opdsNextButton.node(),
                               opdsDetailsButton.node(),
                               opdsCancelButton.node(),
                               opdsSearch.node(),
                               opdsFindButton.node(),
                               opdsRetryButton.node(),
                               libraryPane.node()};
    const auto focused = app.router().focused();
    const auto found = std::ranges::find(order, focused.value_or(Node<Widget>{}));

    if (found == std::end(order)) {
      return false;
    }

    const auto start = static_cast<std::size_t>(found - std::begin(order));

    // The router remains the authority for hidden, disabled and retired nodes.
    // Never traverse unrelated controls or swallow callback/lifetime errors.
    for (std::size_t step = 1; step <= std::size(order); ++step) {
      const auto index =
        reverse ? (start + std::size(order) - step) % std::size(order) : (start + step) % std::size(order);
      const auto result = app.router().setFocus(order[index]);

      if (result) {
        return true;
      }

      if (result.error() != TreeError::INVALID_ARGUMENT) {
        return std::unexpected(result.error());
      }
    }

    return false;
  }

  std::optional<std::filesystem::path> pendingOpen;
  std::function<void(LibraryOpenRequest, std::optional<ManagedBookPosition>)> openResolvedBook;
  std::optional<DelimitedView> pendingDelimitedView;      ///< Queued view change, outside routed widget borrows.
  std::function<void(DelimitedView)> changeDelimitedView; ///< Reopen the current delimited source after dispatch.
  ui::FileDialog bookChooser, folderChooser;
  ui::Ref<Dialog> renameDialog;
  ui::Ref<LineEdit> renameName;
  ui::Ref<Label> renameDiagnostic;
  std::function<void()> serviceFileMutation;
  ui::Ref<Dialog> textEncodingChooser;
  ui::Ref<Dialog> documentInfo;
  ui::Ref<Label> documentInfoTitle;
  ui::Ref<LineEdit> documentInfoFile, documentInfoPath;
  std::string documentInfoCaption; ///< Unprefixed metadata title currently shown by the inspector.
  std::filesystem::path documentInfoSource;              ///< Owning path currently shown by the shared inspector.
  ui::Ref<Dialog> documentLinks;                         ///< Scene-owned, display-only document address inspector.
  ui::Ref<Label> documentLinkTitle, documentLinkCounter; ///< Selected label preview and ordinal.
  ui::Ref<LineEdit> documentLinkAddress;                 ///< Read-only, horizontally scrollable retained URI/key.
  std::size_t documentLinkIndex{};                       ///< Current O(1) index into the admitted immutable document.

  ui::Ref<Dialog> settingsDialog;            ///< Observes the scene-owned Settings modal.
  ui::Ref<Dialog> appearanceDialog;          ///< Observes the scene-owned native selector dialog.
  ui::Ref<ThemeSelector> appearanceSelector; ///< Weak facade for the scene-owned native selector view.
  ui::ThemeSelectionRef appearanceSelection; ///< Observes the native model to cancel previews after recovery close.
  ui::Ref<Label> settingsTheme;              ///< Observes the committed-mode label in Settings.
  ui::Ref<Label> settingsLayout;             ///< Observes the requested one/two-page arrangement.
  ui::Ref<Label> settingsSourceNumbers, settingsFocusMarker, settingsReadingWidth, settingsSourceWidth;
  ui::Ref<Button> settingsBookStyle, settingsBookIndent, settingsParagraphGap, settingsHeadingGap;
  ui::Ref<Button> settingsHyphenation, settingsBookAlignment;
  ui::Ref<Button> settingsFormulaFont, settingsLabelFont; ///< Independent, scene-owned raster font choices.
  ui::Ref<Label> settingsKeymap;                          ///< Observes the effective keymap profile in Settings.
  bool appearanceRequested{};     ///< Defers native opening until layout and gates input in the meantime.
  bool appearanceClosedPending{}; ///< Queues preview cleanup and Settings reopening after dismissal.
  bool settingsRequested{};       ///< Queues Settings opening after the current modal has closed.
  ui::Ref<Menu> encodingMenu;
  ui::Ref<ScrollArea> encodingScroll;
  ui::Ref<Button> encodingPreferredButton;
  ui::ActionRef encodingPreferred;
  bool encodingResetPending{};
  bool encodingMenuResetPending{};
  std::optional<std::size_t> lastEncodingSelected;
  std::uint64_t lastEncodingHeight{};

  struct EncodedOpen {
    std::filesystem::path path;
    TextEncoding encoding;
  };

  std::optional<EncodedOpen> pendingEncodedOpen;
  bool chooserFocusPending{};
  bool chooserFolderFocus{};
  std::function<void(const std::filesystem::path &)> openBook;
  std::function<void(const std::filesystem::path &, TextEncoding)> openEncodedBook;
  std::function<void(bool)> showBookDetails;
  ui::Ref<ScrollArea> commandScroll;
  ui::Ref<Menu> menu;
  ReaderPane pane;
  std::vector<ui::ActionRef> menuActions;
  bool sidebar{};
  bool compactCommands{};
  bool returnToBook{};
  bool libraryFilterChanged{};

  /** @brief Update the selected address without reading source data or activating it.
   * @param index Existing document-link ordinal, clamped to the current immutable index.
   * @throws ReaderError If the scene cannot update its owned controls.
   */
  void showDocumentLink(std::size_t index) {
    const auto count = model_->sdk ? model_->sdk->linkCount() : 0;

    if (!count)
      return;

    documentLinkIndex = std::min(index, count - 1);
    const auto link = model_->sdk->linkAt(documentLinkIndex);

    if (!link)
      return;

    std::string title;
    bool shortened{};
    std::size_t inspectedRuns{};

    for (const auto &span : link->spans) {
      if (inspectedRuns++ == LINK_LABEL_PREVIEW_RUNS) {
        shortened = true;
        break;
      }

      auto take = std::min(LINK_LABEL_PREVIEW_BYTES - title.size(), span.text.size());

      while (take && take < span.text.size() && (static_cast<unsigned char>(span.text[take]) & 0xc0) == 0x80)
        --take;

      title.append(span.text, 0, take);

      if (take != span.text.size()) {
        shortened = true;
        break;
      }
    }

    if (shortened)
      title += "...";

    ReadingModel::require(documentLinkTitle.text().set(sanitizeText(title)).result(), "Could not show link label.");
    ReadingModel::require(
      documentLinkCounter.text().set(std::format("Link {} of {}", documentLinkIndex + 1, count)).result(),
      "Could not show link ordinal.");
    std::string address;

    if (link->address.size() > LINK_ADDRESS_FIELD_BYTES)
      address = "Address exceeds the inspector field limit; use View source.";
    else {
      auto valid = GraphemeText::from(link->address);
      address = valid ? sanitizeText(link->address) : "Invalid UTF-8 address; use View source.";
    }

    ReadingModel::require(documentLinkAddress.text().set(address).result(), "Could not show link address.");
  }

  /** @brief Inspect the first link in or after the visible paragraph; never open its target.
   * @throws ReaderError If the scene cannot update or open its owned controls.
   */
  void showDocumentLinks() {
    const auto count = model_->sdk ? model_->sdk->linkCount() : 0;

    if (!count)
      return;

    const auto block = model_->currentText && model_->currentText->resource == model_->sdk->source()->resource()
                         ? std::visit(
                             [](const auto &position) {
                               return position.block.value - 1;
                             },
                             model_->currentText->position)
                         : 0;
    std::size_t first{}, end = count;

    while (first < end) {
      const auto middle = first + (end - first) / 2;
      const auto link = model_->sdk->linkAt(middle);

      if (link && link->block < block)
        first = middle + 1;
      else
        end = middle;
    }

    closeSettings();
    showDocumentLink(first < count ? first : count - 1);
    ReadingModel::require(documentLinks.open().result(), "Could not open link addresses.");
  }

  /** @param direction Negative selects the previous address; positive selects the next.
   * @throws ReaderError If the selected address cannot be displayed.
   */
  void stepDocumentLink(int direction) {
    const auto count = model_->sdk ? model_->sdk->linkCount() : 0;

    if (!count)
      return;

    const auto index = direction < 0 ? (documentLinkIndex ? documentLinkIndex - 1 : 0)
                       : direction > 0 && documentLinkIndex < count - 1 ? documentLinkIndex + 1
                                                                        : documentLinkIndex;
    showDocumentLink(index);
  }

  bool chooserOpened() const {
    return bookmarks->opened() || model_->bookmarkUi->requested || renameDialog.opened().value_or(false) ||
           bookChooser.opened() || folderChooser.opened() || textEncodingChooser.opened().value_or(false) ||
           settingsDialog.opened().value_or(false) || documentInfo.opened().value_or(false) ||
           documentLinks.opened().value_or(false) || appearanceDialog.opened().value_or(false) || appearanceRequested ||
           model_->resumeBookChooser || model_->resumeFolderChooser || model_->resumeRename ||
           model_->resumeDocumentInfo.has_value();
  }

  /** @brief Dismiss Settings if open, preserving its deferred focus return.
   * @throws ReaderError If Settings cannot be dismissed.
   */
  void closeSettings() {
    if (settingsDialog.opened().value_or(false)) {
      ReadingModel::require(settingsDialog.dismiss().result(), "Could not close Settings.");
    }
  }

  /** @brief Restore pending modals after the host has valid arranged geometry.
   * @throws ReaderError If a pending modal cannot be restored.
   */
  void restoreDialogs() {
    if (model_->resumeDocumentInfo) {
      const auto &request = *model_->resumeDocumentInfo;

      showDocumentInfo(request.title, request.source);
      ReadingModel::require(request.pathFocused ? documentInfoPath.focus() : documentInfoFile.focus(),
                            "Could not restore the inspector field focus.");
      model_->resumeDocumentInfo.reset();
      chooserFocusPending = false;

      return;
    }

    if (model_->resumeRename) {
      model_->resumeRename = false;
      ReadingModel::require(renameDialog.open().result(), "Could not restore Rename after resize.");
      ReadingModel::require(renameName.focus(), "Could not focus the rename field.");

      return;
    }

    if (model_->resumeBookChooser) {
      chooserFocusPending = false;

      const auto restored =
        model_->bookChooserCheckpoint ? bookChooser.resume(*model_->bookChooserCheckpoint) : bookChooser.open();

      ReadingModel::require(restored, "Could not restore the book chooser after resize.");
      model_->resumeBookChooser = false;
      model_->bookChooserCheckpoint.reset();

      return;
    }

    if (model_->resumeFolderChooser) {
      chooserFocusPending = false;

      const auto restored = model_->folderChooserCheckpoint
                              ? folderChooser.resume(*model_->folderChooserCheckpoint)
                              : folderChooser.open(model_->selectedLibraryRoot.value_or(std::filesystem::path{}));

      ReadingModel::require(restored, "Could not restore the folder chooser after resize.");
      model_->resumeFolderChooser = false;
      model_->folderChooserCheckpoint.reset();

      return;
    }

    if (model_->resumeAppearance || appearanceRequested) {
      model_->resumeAppearance = false;
      appearanceRequested = false;
      chooserFocusPending = false;

      // Dismissing Settings invalidates host geometry. Both a new request and
      // resize restoration wait for the completed layout before native open.
      if (!appearanceSelector.open()) {
        model_->notice = "Appearance needs a larger terminal. Open Menu / Settings to retry.";
        model_->resumeSettings = true;
      }
    }

    if (model_->resumeSettings) {
      model_->resumeSettings = false;
      ReadingModel::require(settingsDialog.open().result(), "Could not restore Settings after resize.");
    }
  }

  void layout(Application &app, CellSize size) {
    if (pathEntry.node() != Node<portals::Row>{}) {
      check(app.tree().setVisible(pathEntry.node(), model_->pathEditor));
      check(app.tree().setVisible(folderPanel.node(), model_->folderControls));
      check(app.tree().setVisible(catalogueForm.node(), model_->catalogueEditor));
    }

    if (mainBody.node() != Node<portals::Row>{}) {
      check(app.tree().setVisible(mainBody.node(), !model_->libraryVisible));
      check(app.tree().setVisible(libraryContainer.node(), model_->libraryVisible && !model_->cardVisible));
      check(app.tree().setVisible(cardContainer.node(), model_->cardVisible));
      check(app.tree().setVisible(localLibraryControls.node(), !model_->opdsVisible));
      check(app.tree().setVisible(localFolderActions.node(), !model_->libraryQuery.downloadedOnly));
      check(app.tree().setVisible(downloadControls.node(), model_->libraryQuery.downloadedOnly));
      check(app.tree().setVisible(opdsControls.node(), model_->opdsVisible));
      check(app.tree().setVisible(opdsManagerControls.node(), model_->opdsState->manager));
      check(app.tree().setVisible(opdsBrowseControls.node(), !model_->opdsState->manager));
      check(app.tree().setEnabled(opdsSearch.node(), !model_->opdsState->busy && model_->opdsState->canSearch));
      check(app.tree().setVisible(opdsErrorPanel.node(), !model_->opdsState->error.empty()));

      if (opdsErrorSeen != model_->opdsState->error) {
        opdsErrorSeen = model_->opdsState->error;
        check(app.tree().invalidate(opdsErrorMessage.node(), Invalidation::LAYOUT));
      }

      check(app.tree().setVisible(cardCover.node(), model_->preference.images &&
                                                      model_->cardState->details.cover.has_value() &&
                                                      model_->cardCoverError.empty()));
      SizePolicy coverPolicy = DEFAULT_VIEWPORT_POLICY;
      const auto coverColumns = std::clamp(size.width / BOOK_CARD_COVER_COLUMN_DIVISOR, BOOK_CARD_MIN_COVER_COLUMNS,
                                           BOOK_CARD_MAX_COVER_COLUMNS);
      coverPolicy.width = {.preferred = coverColumns, .maximum = coverColumns, .mode = SizeMode::FIXED};
      check(setSizePolicy(app.tree(), cardCover.node(), coverPolicy));
    }

    const bool wasFullPageContents = model_->fullPageContents();
    const auto focused = app.router().focused();
    const bool contentsHadFocus = focused && *focused == contentsPane.node();
    const bool bookHadFocus = focused && *focused == pane.node();
    const bool menuHadFocus = focused && app.tree().contains(commandScroll.node(), *focused).value_or(false);

    viewport_ = size;
    wide_ = size.width >= SIDEBAR_MIN_COLUMNS && size.height >= SIDEBAR_MIN_ROWS;
    model_->contentsSidebar = model_->contents && size.width >= CONTENTS_MIN_COLUMNS && size.height >= SIDEBAR_MIN_ROWS;

    const bool showRecent = model_->recentVisible;
    const bool showContents = !showRecent && model_->contents;
    const bool showCommands = !showRecent && !showContents && (wide_ ? sidebar : compactCommands);
    const bool showReading = !showRecent && !model_->fullPageContents() && (wide_ || !compactCommands);

    check(app.tree().setVisible(recentFrame.node(), showRecent));
    check(app.tree().setVisible(commandContainer.node(), showCommands));
    check(app.tree().setVisible(contentsFrame.node(), showContents));
    check(app.tree().setVisible(readingFrame.node(), showReading));

    SizePolicy policy = DEFAULT_VIEWPORT_POLICY;

    if (wide_) {
      policy.width = {.preferred = SIDEBAR_COLUMNS, .maximum = SIDEBAR_COLUMNS, .mode = SizeMode::FIXED};
    }

    check(setSizePolicy(app.tree(), commandContainer.node(), policy));
    check(setSizePolicy(app.tree(), contentsFrame.node(), model_->contentsSidebar ? policy : DEFAULT_VIEWPORT_POLICY));

    if (showContents && (menuHadFocus || (wasFullPageContents && bookHadFocus))) {
      checkFocus(contentsPane.focus());
    } else if ((!showContents && contentsHadFocus) || (!showCommands && menuHadFocus)) {
      checkFocus(showRecent ? recentPane.focus() : showCommands ? menu.focus() : pane.focus());
    }

    commandsVisible_ = showCommands && !model_->libraryVisible;
  }

  bool commandsVisible() const noexcept {
    return commandsVisible_;
  }

  void read(Application &app) {
    model_->closeCard();
    model_->pathEditor = false;
    model_->libraryVisible = false;
    model_->recentVisible = false;
    sidebar = false;
    compactCommands = false;
    layout(app, viewport_);
  }

  void showRecent(Application &app) {
    model_->pathEditor = false;
    model_->closeCard();
    model_->libraryVisible = false;
    model_->reloadRecent();
    model_->notice.clear();
    model_->recentVisible = true;
    layout(app, viewport_);
    checkFocus(recentPane.focus());
  }

  void showContents(Application &app) {
    model_->pathEditor = false;
    model_->closeCard();
    model_->libraryVisible = false;
    model_->recentVisible = false;
    if (model_->contentsCount() == 0) {
      return;
    }

    model_->notice.clear();
    model_->comicScroll.clear();
    model_->contents = true;
    compactCommands = false;
    sidebar = true;
    layout(app, viewport_);
    checkFocus(contentsPane.focus());
  }

  void toggle(Application &app) {
    model_->pathEditor = false;
    model_->closeCard();
    if (model_->libraryVisible) {
      model_->libraryVisible = false;
      sidebar = true;
      compactCommands = !wide_;
      layout(app, viewport_);
      checkFocus(menu.focus());

      return;
    }

    model_->libraryVisible = false;
    if (model_->recentVisible) {
      model_->recentVisible = false;
      model_->contents = false;
      sidebar = true;
      compactCommands = !wide_;
    } else if (model_->contents) {
      model_->contents = false;
      sidebar = true;
      compactCommands = !wide_;
    } else if (wide_) {
      sidebar = !sidebar;
      compactCommands = sidebar;
    } else {
      compactCommands = !compactCommands;
      sidebar = compactCommands;
    }

    layout(app, viewport_);
    checkFocus(commandsVisible_ ? menu.focus() : pane.focus());
  }

  void focusAfterChooser(Application &app) {
    // A later command in the same batch may already have changed surfaces.
    if (model_->resumeSearch || model_->resumeBoundedSearch)
      return;
    const auto focused = app.router().focused();
    if (model_->contents && focused && *focused == contentsPane.node())
      return;
    if (model_->cardVisible) {
      if (focused && *focused == cardCover.node())
        return;
      checkFocus(cardText.focus());
    } else if (model_->libraryVisible) {
      const std::array<Node<Widget>, 5> editors{libraryFilter.node(), libraryRoot.node(), opdsSearch.node(),
                                                opdsName.node(), opdsUrl.node()};
      if (focused && std::ranges::find(editors, *focused) != editors.end())
        return;
      checkFocus(chooserFolderFocus && model_->folderControls && !model_->opdsVisible ? libraryRoot.focus()
                                                                                      : libraryPane.focus());
    } else if (model_->recentVisible) {
      checkFocus(recentPane.focus());
    } else if (model_->fullPageContents()) {
      checkFocus(contentsPane.focus());
    } else if (commandsVisible_) {
      checkFocus(menu.focus());
    } else {
      checkFocus(pane.focus());
    }
  }

  void serviceInput(Application &app) {
    serviceFileMutation();
    if (bookmarks->opened() && model_->bookmarkUi->bookGeneration != model_->bookGeneration)
      bookmarks->close();
    bookmarks->service(app, model_->palette, viewport_);
    if (model_->namedBookmarkClosed) {
      model_->namedBookmarkClosed = false;
      chooserFocusPending = true;
      chooserFolderFocus = false;
    }
    // The catalogue intentionally coalesces pending path lookups. Complete this
    // short identity lookup before dispatching any competing book-open lookup.
    if (model_->namedBookmarkLookup)
      return;
    // A close and another open can share one input batch. Domain/focus intents
    // must wait until the currently mounted modal has actually closed.
    if (chooserOpened())
      return;

    if (model_->namedBookmarkJump) {
      const auto [generation, id] = *model_->namedBookmarkJump;

      model_->namedBookmarkJump.reset();
      try {
        if (generation != model_->bookGeneration)
          throw ReaderError(ErrorCode::IO_ERROR, "Book changed; reopen Bookmarks.");
        model_->jumpNamedBookmark(id);
        returnToBook = true;
      } catch (const ReaderError &error) {
        model_->notice = "Bookmark not opened: " + std::string(error.what());
      }
    }

    if (appearanceClosedPending) {
      appearanceClosedPending = false;
      const auto snapshot =
        ReadingModel::require(appearanceSelection.snapshot(), "Could not inspect appearance preview.");

      if (snapshot->status == ui::ThemeSelectionStatus::ACTIVE) {
        // The SDK's recovery close can retain a preview. Reader always returns
        // to the committed mode before returning to its other surfaces.
        ReadingModel::require(appearanceSelection.cancel(), "Could not restore Reader colors.");
      }

      settingsRequested = true;
    }

    if (settingsRequested) {
      settingsRequested = false;
      chooserFocusPending = false;
      ReadingModel::require(settingsDialog.open().result(), "Could not open Settings.");

      return;
    }

    if (model_->textEncodingCandidate) {
      const auto preferred = model_->textEncodingSuggestion.value_or(TextEncoding::UTF8);
      auto metadata = ReadingModel::require(encodingPreferred.snapshot(), "Could not inspect encoding choice.");
      auto updated = *metadata;

      updated.caption = std::string(model_->textEncodingSuggestion ? "Suggested: " : "UTF-8: ") +
                        std::string(textEncodingName(preferred));
      ReadingModel::require(encodingPreferred.set(std::move(updated)).result(), "Could not update encoding choice.");
      ReadingModel::require(textEncodingChooser.open().result(), "Could not open the text encoding chooser.");
      encodingResetPending = true;
      return;
    }
    if (chooserFocusPending) {
      chooserFocusPending = false;
      layout(app, viewport_);
      focusAfterChooser(app);
    }
    if (model_->cardFocusPending) {
      model_->cardFocusPending = false;
      layout(app, viewport_);
      checkFocus(cardText.focus());
    }
    if (libraryFilterChanged) {
      libraryFilterChanged = false;
      auto text = libraryFilter.text().get().value_or("");

      if (text.size() <= 512) {
        model_->libraryFilterValid = true;
        model_->libraryQuery.text = std::move(text);
        model_->libraryQuery.offset = 0;
        queryLibrary();
      } else {
        model_->libraryFilterValid = false;
        model_->notice = "Library search is limited to 512 UTF-8 bytes.";
      }
    }

    if (model_->resolvedLibraryOpen) {
      auto request = std::move(*model_->resolvedLibraryOpen);
      auto identity = std::move(model_->resolvedLibraryIdentity);

      model_->resolvedLibraryOpen.reset();
      model_->resolvedLibraryIdentity.reset();
      openResolvedBook(std::move(request), std::move(identity));
    }

    if (pendingOpen) {
      auto path = std::move(*pendingOpen);

      pendingOpen.reset();
      pendingEncodedOpen.reset();
      pendingDelimitedView.reset();
      openBook(path);
    } else if (pendingEncodedOpen) {
      auto request = std::move(*pendingEncodedOpen);

      pendingEncodedOpen.reset();
      openEncodedBook(request.path, request.encoding);
    } else if (pendingDelimitedView) {
      const auto view = *pendingDelimitedView;

      pendingDelimitedView.reset();
      changeDelimitedView(view);
    }

    if (!returnToBook) {
      return;
    }

    // Routed custom-widget callbacks only publish intent. Focus/visibility
    // mutations run after dispatch, outside the widget's tree borrow.
    returnToBook = false;
    read(app);
    checkFocus(pane.focus());
  }

  void showLibrary(Application &app) {
    model_->pathEditor = false;
    if (model_->cardVisible) {
      closeBookDetails(app);
      return;
    }
    model_->libraryVisible = !model_->libraryVisible;
    model_->notice.clear();

    if (model_->libraryVisible) {
      layout(app, viewport_);

      if (model_->opdsVisible)
        model_->opds->start();
      else
        model_->library->start();
      checkFocus(libraryPane.focus());
    } else {
      // Leaving the library also closes the compact menu that opened it.
      read(app);
      checkFocus(pane.focus());
    }
  }

  void closeBookDetails(Application &app) {
    if (model_->cardOriginRemote && model_->opdsState->revision == model_->cardOriginRemote->revision)
      model_->libraryIndex = model_->cardOriginIndex;
    else if (!model_->opdsVisible) {
      const auto &books = model_->libraryState->page->books;
      for (std::size_t i = 0; i < books.size(); ++i)
        if (books[i].id == model_->cardOriginLocal)
          model_->libraryIndex = i;
    }
    model_->closeCard();
    layout(app, viewport_);
    checkFocus(libraryPane.focus());
  }

  /** @brief Inspect the current selected local publication without retaining a borrow.
   * @return Current page element, or null while a different query/frame is pending; valid only in this dispatch.
   */
  const LibraryBook *selectedLocalBook() const {
    const auto &state = *model_->libraryState;

    if (!model_->libraryVisible || model_->opdsVisible || model_->cardVisible || state.busy ||
        !model_->libraryFilterValid || state.queryGeneration != model_->libraryQueryGeneration ||
        model_->libraryIndex >= state.page->books.size() ||
        !model_->libraryFrame.acceptsSelection(model_->bookGeneration, false, model_->opdsState->revision,
                                               model_->opdsState->busy, state.page, model_->libraryIndex)) {
      return nullptr;
    }

    return &state.page->books[model_->libraryIndex];
  }

  /** @brief Open the shared read-only identity inspector for a book or a selected library record.
   * @param title Owning caller's title, copied into the label during this call.
   * @param source Selected local path, copied for inspection and Copy path without opening the book.
   */
  void showDocumentInfo(const std::string &title, const std::filesystem::path &source) {
    documentInfoCaption = title;
    documentInfoSource = source.is_absolute() ? source : std::filesystem::absolute(source);
    ReadingModel::require(documentInfoTitle.text().set("Title: " + sanitizeText(title)).result(),
                          "Could not set document title.");
    ReadingModel::require(documentInfoFile.text().set(sanitizeText(pathText(documentInfoSource.filename()))).result(),
                          "Could not set document filename.");
    ReadingModel::require(documentInfoPath.text().set(pathText(documentInfoSource)).result(),
                          "Could not set document path.");
    ReadingModel::require(documentInfo.open().result(), "Could not open document information.");
  }

  void queryLibrary() {
    if (!model_->libraryFilterValid) {
      model_->notice = "Library search is limited to 512 UTF-8 bytes.";

      return;
    }
    model_->libraryIndex = 0;
    model_->notice.clear();
    model_->libraryQueryGeneration = model_->library->requestQuery(model_->libraryQuery);
  }

  void libraryPage(int direction) {
    const auto limit = model_->libraryQuery.limit;

    if (direction < 0) {
      model_->libraryQuery.offset = model_->libraryQuery.offset > limit ? model_->libraryQuery.offset - limit : 0;
    } else if (model_->libraryQuery.offset + limit < model_->libraryState->page->total) {
      model_->libraryQuery.offset += limit;
    } else {
      return;
    }

    queryLibrary();
  }

  void activateLibrary() {
    if (model_->opdsVisible) {
      model_->opds->activate(model_->libraryIndex, model_->opdsState->revision);
      return;
    }
    if (!model_->libraryFilterValid || model_->libraryState->queryGeneration != model_->libraryQueryGeneration ||
        model_->libraryIndex >= model_->libraryState->page->books.size())
      return;

    const auto &book = model_->libraryState->page->books[model_->libraryIndex];

    if (book.locations.empty()) {
      model_->notice = "No local copy of this publication.";

      return;
    }

    const auto available = std::ranges::find_if(book.locations, &LibraryLocation::available);

    if (model_->libraryQuery.downloadedOnly && available == book.locations.end()) {
      model_->notice = "Downloaded copy is unavailable. Full path is still available.";

      return;
    }

    pendingOpen = available == book.locations.end() ? book.locations.front().path : available->path;
  }

  std::expected<void, TreeError> revealSelection(Application &app, const LayoutSnapshot &snapshot) {
    if (textEncodingChooser.opened().value_or(false)) {
      const auto area = snapshot.geometry(encodingScroll.node());

      if (!area)
        return std::unexpected(area.error());
      if (!area->scrollArea || !area->visible)
        return {};

      std::optional<std::size_t> selected;
      if (auto result = app.tree().read(encodingMenu.node(),
                                        [&](const Menu &value) {
                                          selected = value.selectedIndex();
                                        });
          !result)
        return result;

      const auto height = static_cast<std::uint64_t>(area->scrollArea->placement.viewport.height);
      if (selected && height && (selected != lastEncodingSelected || height != lastEncodingHeight)) {
        lastEncodingSelected = selected;
        lastEncodingHeight = height;
        const auto old = area->scrollArea->verticalOffset.raster;
        const auto next = *selected < old ? *selected : *selected - old >= height ? *selected - height + 1 : old;

        if (next != old) {
          const auto moved = encodingScroll.setOffset(ScrollAxis::VERTICAL, {next, 0});
          if (!moved)
            return std::unexpected(TreeError::CALLBACK_FAILED);
        }
      }
    } else {
      lastEncodingSelected.reset();
      lastEncodingHeight = 0;
    }
    if (!commandsVisible_) {
      lastSelected_.reset();

      return {};
    }

    const auto area = snapshot.geometry(commandScroll.node());

    if (!area) {
      return std::unexpected(area.error());
    }

    if (!area->scrollArea || !area->visible) {
      return {};
    }

    const auto height = static_cast<std::uint64_t>(area->scrollArea->placement.viewport.height);
    std::optional<std::size_t> selected;

    if (auto result = app.tree().read(menu.node(),
                                      [&](const Menu &value) {
                                        selected = value.selectedIndex();
                                      });
        !result) {
      return result;
    }

    // Native Menu exposes the original action index. Hidden entries occupy no
    // rows, so scroll geometry must use the corresponding visible ordinal.
    if (selected) {
      std::size_t ordinal{};

      for (std::size_t index = 0; index < *selected; ++index) {
        const auto metadata = menuActions.at(index).snapshot();

        if (!metadata) {
          return std::unexpected(metadata.error());
        }

        ordinal += (*metadata)->visible;
      }

      selected = ordinal;
    }

    if (!selected || height == 0 || (selected == lastSelected_ && height == lastHeight_)) {
      return {};
    }

    lastSelected_ = selected;
    lastHeight_ = height;

    const auto old = area->scrollArea->verticalOffset.raster;
    auto next = old;

    if (*selected < old) {
      next = *selected;
    } else if (*selected - old >= height) {
      next = *selected - height + 1;
    }

    if (next != old) {
      const auto moved = commandScroll.setOffset(ScrollAxis::VERTICAL, {next, 0});

      if (!moved) {
        return std::unexpected(TreeError::CALLBACK_FAILED);
      }
    }

    return {};
  }

private:
  static constexpr int SIDEBAR_MIN_COLUMNS = 100;
  static constexpr int CONTENTS_MIN_COLUMNS = 120;
  static constexpr int SIDEBAR_MIN_ROWS = 18;
  static constexpr int SIDEBAR_COLUMNS = 35;

  static void check(std::expected<void, TreeError> result) {
    if (!result) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not arrange Reader controls.");
    }
  }

  static void checkFocus(std::expected<void, ManagedError> result) {
    if (!result) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not focus Reader navigation.");
    }
  }

  std::shared_ptr<ReadingModel> model_;
  CellSize viewport_;
  bool wide_{};
  bool commandsVisible_{};
  std::optional<std::size_t> lastSelected_;
  std::uint64_t lastHeight_{};
};

auto documentLinksDialog(const std::shared_ptr<ReaderChrome> &chrome) {
  return ui::dialog(
    chrome->documentLinks, "Link addresses",
    ui::vbox(
      ui::label(chrome->documentLinkCounter, "").flexX(1), ui::label(chrome->documentLinkTitle, "").flexX(1),
      ui::label("Address (Left/Right to scroll)"),
      ui::lineEdit(chrome->documentLinkAddress, "",
                   ui::LineEditConfig{.options = {.limits = {LINK_ADDRESS_FIELD_BYTES, LINK_ADDRESS_FIELD_BYTES,
                                                             LINK_ADDRESS_FIELD_BYTES, LINK_ADDRESS_FIELD_BYTES * 2},
                                                  .readOnly = true}})
        .flexX(1),
      ui::label("Relative paths use this document's folder."),
      ui::hbox(ui::button("Previous",
                          [weak = std::weak_ptr(chrome)] {
                            if (const auto owner = weak.lock())
                              owner->stepDocumentLink(-1);
                          }),
               ui::button("Next",
                          [weak = std::weak_ptr(chrome)] {
                            if (const auto owner = weak.lock())
                              owner->stepDocumentLink(1);
                          }),
               ui::button("Close", [weak = std::weak_ptr(chrome)] {
                 if (const auto owner = weak.lock())
                   ReadingModel::require(owner->documentLinks.dismiss().result(), "Could not close link addresses.");
               }))));
}

// Search owns immutable model pins; its callbacks stay on the application's UI thread.
class BookSearch final : public std::enable_shared_from_this<BookSearch> {
public:
  BookSearch(std::shared_ptr<ReadingModel> model, std::shared_ptr<ReaderChrome> chrome)
      : model_(std::move(model)), chrome_(std::move(chrome)) {
  }

  ui::Ref<FindBar> bar;

  void attach(ManagedScene &scene, Application &app) {
    auto source = scene.model<BookSearchRow>(makeBookSearchSource({}, revision_));

    if (!source) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not create book search model.");
    }

    source_ = *source;
    app_ = &app;
  }

  ui::FindBarConfig configuration() {
    ui::FindBarConfig config;

    const auto weak = weak_from_this();

    config.previousLabel = TextValue{std::string_view{"Prev"}};
    config.nextLabel = TextValue{std::string_view{"Next"}};
    config.selected = [weak](FindMatch match) {
      if (const auto self = weak.lock()) {
        self->selected(std::move(match));
      }
    };
    config.searchFailed = [weak](FindSearchError error) {
      if (const auto self = weak.lock(); self && self->visible_) {
        self->model_->searchMatch = {};
        self->model_->pendingSearchJump = false;
        self->model_->notice = error == FindSearchError::LIMIT_EXCEEDED ? "Book exceeds the text search limits."
                                                                        : "Book search unavailable for this query.";
        self->refresh();
      }
    };

    return config;
  }

  ManagedModel<BookSearchRow> source() const {
    return source_;
  }

  void show() {
    if (model_->textFile || !model_->hasText) {
      return;
    }

    model_->notice.clear();

    try {
      if (generation_ != model_->bookGeneration) {
        publish(makeBookSearchSource(model_->document, nextRevision()));
        generation_ = model_->bookGeneration;
      }
    } catch (const ReaderError &error) {
      model_->notice = error.what();
      refresh();

      return;
    }

    if (!visible_) {
      origin_ = model_->bookmark();
      model_->searchOrigin = origin_;
      originContents_ = model_->contents;
      model_->searchOriginContents = originContents_;
      visible_ = true;
      model_->resumeSearch = true;
    }

    model_->contents = model_->contents && model_->contentsSidebar;
    chrome_->read(*app_);
    check(app_->tree().setVisible(bar.node(), true));

    if (!lastQuery_.empty() && bar.text().get().value_or("").empty()) {
      bar.text() = lastQuery_;
    }

    check(bar.editor().focus());
    refresh();
  }

  void navigate(bool reverse) {
    if (!visible_) {
      show();

      return;
    }

    const auto match = bar.navigate(reverse ? FindDirection::PREVIOUS : FindDirection::NEXT);

    if (!match) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not navigate book search.");
    }

    // A one-match search has no ordinal change and therefore no selected callback.
    if (*match && !model_->pendingSearchJump) {
      selected(*match);
    }
  }

  void resetBook() {
    visible_ = false;
    model_->resumeSearch = false;
    model_->searchOrigin.reset();
    model_->searchOriginContents = false;
    generation_ = 0;
    lastQuery_.clear();
    model_->searchMatch = {};
    model_->pendingSearchJump = false;
    check(app_->tree().setVisible(bar.node(), false));

    // Path submission runs inside an editor callback. Mutate the other editor
    // only after dispatch, while fencing old source results immediately.
    pendingReset_ = true;
    publish(makeBookSearchSource({}, nextRevision()));
  }

  void checkpoint() {
    model_->lastSearchQuery = bar.text().get().value_or("");
    model_->resumeSearch = visible_;
    if (visible_) {
      model_->searchOrigin = origin_;
      model_->searchOriginContents = originContents_;
    }
  }

  void resume() {
    if (model_->textFile || !model_->resumeSearch || !model_->hasText)
      return;
    const auto origin = model_->searchOrigin;
    const auto originContents = model_->searchOriginContents;
    lastQuery_ = model_->lastSearchQuery;
    show();
    if (origin)
      origin_ = *origin;
    originContents_ = originContents;
    model_->searchOriginContents = originContents;
  }

  void service() {
    if (!pendingReset_) {
      return;
    }

    // The bar is already hidden; use a programmatic text update rather than
    // the Clear input command, which requires an input-eligible widget.
    const auto cleared = bar.text().set("");

    if (!cleared.result()) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not reset book search query.");
    }

    pendingReset_ = false;
  }

  bool input(const InputEvent &event) {
    if (model_->textFile)
      return false;

    const auto *key = std::get_if<KeyEvent>(&event);

    if (!visible_ || !key || key->action == KeyAction::RELEASE) {
      return false;
    }

    if (key->key == InputKey::ESCAPE) {
      close(true);

      return true;
    }

    const auto focused = app_->router().focused();

    if (key->key == InputKey::ENTER && focused && *focused == bar.editor().node()) {
      close(false);

      return true;
    }

    return false;
  }

  void validate() {
    if (model_->textFile)
      return;
    if (model_->searchMatch &&
        (!visible_ || model_->searchMatch.sourceRevision() != revision_ || generation_ != model_->bookGeneration ||
         !bar.current(model_->searchMatch).value_or(false))) {
      model_->searchMatch = {};
      model_->pendingSearchJump = false;
    }
  }

private:
  template <class Error> static void check(std::expected<void, Error> result) {
    if (!result) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not arrange book search.");
    }
  }

  std::uint64_t nextRevision() const {
    if (revision_ == std::numeric_limits<std::uint64_t>::max()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Search revision limit exceeded.");
    }

    return revision_ + 1;
  }

  void publish(std::shared_ptr<const ModelSnapshot<BookSearchRow>> snapshot) {
    auto publisher = source_.publisher();

    if (!publisher || !publisher->publish(snapshot)) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not publish book search source.");
    }

    revision_ = snapshot->revision();
  }

  void selected(FindMatch match) {
    model_->searchMatch = {};
    model_->pendingSearchJump = false;

    if (visible_ && match && match.sourceRevision() == revision_ && generation_ == model_->bookGeneration &&
        bar.current(match).value_or(false) && match.rowId().generation == 1 && match.rowId().value > 0 &&
        match.rowId().value <= model_->document->blocks.size()) {
      model_->searchMatch = std::move(match);
      model_->pendingSearchJump = true;
      model_->contents = model_->contents && model_->contentsSidebar;
      model_->selectedLink.clear();
      model_->notice.clear();
    }

    refresh();
  }

  void close(bool cancel) {
    lastQuery_ = bar.text().get().value_or("");
    model_->lastSearchQuery = lastQuery_;
    model_->resumeSearch = false;
    visible_ = false;
    model_->searchMatch = {};
    model_->pendingSearchJump = false;
    model_->notice.clear();

    if (!bar.clear()) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not clear book search.");
    }

    check(app_->tree().setVisible(bar.node(), false));

    if (cancel && generation_ == model_->bookGeneration) {
      model_->restoreBookmark(origin_);
      model_->contents = originContents_;
    }

    check(chrome_->pane.focus());
    refresh();
  }

  void refresh() {
    check(app_->tree().invalidate(chrome_->pane.node(), Invalidation::PAINT));
  }

  std::shared_ptr<ReadingModel> model_;
  std::shared_ptr<ReaderChrome> chrome_;
  ManagedModel<BookSearchRow> source_;
  Application *app_{};
  std::uint64_t revision_{1}, generation_{};
  ReadingPosition origin_;
  std::string lastQuery_;
  bool visible_{}, originContents_{}, pendingReset_{};
};

// Bounded document search owns its native session; query/revision checks stay in Portals.
class BoundedSearch final : public std::enable_shared_from_this<BoundedSearch> {
public:
  BoundedSearch(std::shared_ptr<ReadingModel> model, std::shared_ptr<ReaderChrome> chrome)
      : model_(std::move(model)), chrome_(std::move(chrome)) {
  }

  ui::Ref<FindBar> bar;

  void attach(ManagedScene &, Application &app) {
    app_ = &app;
  }

  ui::FindBarConfig configuration() {
    ui::FindBarConfig config;
    const auto weak = weak_from_this();

    config.previousLabel = TextValue{std::string_view{"Prev"}};
    config.nextLabel = TextValue{std::string_view{"Next"}};
    config.selected = [weak](FindMatch match) {
      if (const auto self = weak.lock()) {
        self->selected(std::move(match));
      }
    };

    return config;
  }

  void show() {
    if (!model_->textFile || !model_->hasText)
      return;

    if (!boundedBindingReady(*model_, chrome_->pane.bounded)) {
      return;
    }

    model_->notice.clear();

    if (!visible_) {
      origin_ = model_->bookmark();
      model_->boundedSearchOrigin = origin_;
      originContents_ = model_->contents;
      model_->boundedSearchOriginContents = originContents_;
      generation_ = model_->bookGeneration;
      visible_ = true;
      model_->resumeBoundedSearch = true;
    }

    model_->contents = model_->contents && model_->contentsSidebar;
    chrome_->read(*app_);
    check(app_->tree().setVisible(bar.node(), true));

    if (!lastQuery_.empty() && bar.text().get().value_or("").empty()) {
      bar.text() = lastQuery_;
    }

    check(bar.editor().focus());
    refresh();
  }

  void navigate(bool reverse) {
    if (!model_->textFile)
      return;

    if (!visible_) {
      show();
      return;
    }

    const auto match = bar.navigate(reverse ? FindDirection::PREVIOUS : FindDirection::NEXT);

    if (!match) {
      if (bounded_ui::wouldBlock(match.error())) {
        model_->notice.assign(bounded_ui::BUSY_NOTICE);
        refresh();
        return;
      }

      throw ReaderError(ErrorCode::IO_ERROR, "Could not navigate bounded text search.");
    }
  }

  void resetBook() {
    visible_ = false;
    model_->resumeBoundedSearch = false;
    model_->boundedSearchOrigin.reset();
    model_->boundedSearchOriginContents = false;
    generation_ = 0;
    lastQuery_.clear();
    model_->boundedLastSearchQuery.clear();
    pendingReset_ = false;

    if (app_ && bar.node().id().session) {
      check(app_->tree().setVisible(bar.node(), false));
      pendingReset_ = true;
    }
  }

  void checkpoint() {
    model_->boundedLastSearchQuery = bar.text().get().value_or("");
    model_->resumeBoundedSearch = visible_;

    if (visible_) {
      model_->boundedSearchOrigin = origin_;
      model_->boundedSearchOriginContents = originContents_;
    }
  }

  void resume() {
    if (visible_ || !model_->textFile || !model_->resumeBoundedSearch || !model_->hasText)
      return;

    if (!boundedBindingReady(*model_, chrome_->pane.bounded)) {
      return;
    }

    const auto origin = model_->boundedSearchOrigin;
    const auto originContents = model_->boundedSearchOriginContents;

    lastQuery_ = model_->boundedLastSearchQuery;
    show();

    if (origin)
      origin_ = *origin;
    originContents_ = originContents;
    model_->boundedSearchOrigin = origin_;
    model_->boundedSearchOriginContents = originContents_;
  }

  void service() {
    if (pendingReset_) {
      const auto cleared = bar.text().set("");

      if (!cleared.result()) {
        throw ReaderError(ErrorCode::IO_ERROR, "Could not reset bounded search query.");
      }

      pendingReset_ = false;
    }

    // A resized scene mounts before ReaderScene admits its source binding.
    // Retry the retained search intent only after that binding is ready.
    if (!visible_ && model_->resumeBoundedSearch) {
      resume();
    }
  }

  bool input(const InputEvent &event) {
    if (!model_->textFile)
      return false;

    const auto *key = std::get_if<KeyEvent>(&event);

    if (!visible_ || !key || key->action == KeyAction::RELEASE)
      return false;

    if (key->key == InputKey::ESCAPE) {
      close(true);
      return true;
    }

    const auto focused = app_->router().focused();

    if (key->key == InputKey::ENTER && focused && *focused == bar.editor().node()) {
      close(false);
      return true;
    }

    return false;
  }

private:
  template <class Error> static void check(std::expected<void, Error> result) {
    if (!result)
      throw ReaderError(ErrorCode::IO_ERROR, "Could not arrange bounded text search.");
  }

  void selected(FindMatch match) {
    if (!model_->textFile || !visible_ || !match || !match.sourceByteOffset())
      return;

    model_->notice.clear();
    if (app_) {
      const auto state = documentViewStatus(app_->tree(), chrome_->pane.bounded.node());
      if (state && state->byteOffset != model_->currentSourceByte) {
        model_->currentSourceByte = state->byteOffset;
        model_->unsaved = true;
      }
    }
    refresh();
  }

  void close(bool cancel) {
    lastQuery_ = bar.text().get().value_or("");
    model_->boundedLastSearchQuery = lastQuery_;
    model_->resumeBoundedSearch = false;
    visible_ = false;
    model_->notice.clear();

    if (!bar.clear())
      throw ReaderError(ErrorCode::IO_ERROR, "Could not clear bounded text search.");

    check(app_->tree().setVisible(bar.node(), false));

    if (cancel && generation_ == model_->bookGeneration) {
      model_->restoreBookmark(origin_);
      model_->contents = originContents_;
    }

    check(chrome_->pane.focus());
    refresh();
  }

  void refresh() {
    check(app_->tree().invalidate(chrome_->pane.node(), Invalidation::PAINT));
  }

  std::shared_ptr<ReadingModel> model_;
  std::shared_ptr<ReaderChrome> chrome_;
  Application *app_{};
  std::uint64_t generation_{};
  ReadingPosition origin_;
  std::string lastQuery_;
  bool visible_{}, originContents_{}, pendingReset_{};
};

// Scene hooks coordinate domain intents; SDK activities perform all viewport preparation.
class ReaderScene final : public ApplicationScene {
public:
  ReaderScene(ManagedScene &managed, ReaderPane pane, std::shared_ptr<ReadingModel> model,
              std::shared_ptr<ReaderChrome> chrome, std::shared_ptr<BookSearch> search,
              std::shared_ptr<BoundedSearch> boundedSearch, std::function<void()> synchronizeCommands, PixelSize cell,
              std::function<void()> checkpoint, ReaderKeymap *keys = nullptr,
              std::function<void(std::string_view)> command = {})
      : managed_(managed), pane_(std::move(pane)), model_(std::move(model)), chrome_(std::move(chrome)),
        search_(std::move(search)), boundedSearch_(std::move(boundedSearch)),
        synchronizeCommands_(std::move(synchronizeCommands)), checkpoint_(std::move(checkpoint)),
        keys_(keys ? keys : &defaultKeys_), command_(std::move(command)) {
    boundedViewActive_ = static_cast<bool>(model_->textFile);
    model_->comicCell = cell;
  }

  std::expected<void, TreeError> prepare(Application &app, CellSize size) override {
    if (keySize_ != size) {
      keys_->reset();
      keySize_ = size;
    }
    chrome_->layout(app, size);
    service(app);
    synchronizeCommands_();
    return managed_.prepare(app, size);
  }

  std::expected<bool, TreeError> input(Application &app, const InputEvent &event) override {
    if (model_->comic && model_->comicReady) {
      const auto state = require(imageViewportStatus(app.tree(), pane_.image.node()), "Could not inspect page input.");

      // SDK drag/pan input can invalidate the last observation between host commands.
      model_->comicReady = currentComicGeometry(state) && !model_->pageChanged && !model_->settingsChanged &&
                           !model_->layoutChanged && !model_->pendingPan.x && !model_->pendingPan.y;
    }

    if (model_->namedBookmarkLookup) {
      const auto *key = std::get_if<KeyEvent>(&event);

      if (key && key->action != KeyAction::RELEASE && key->key == InputKey::ESCAPE) {
        model_->namedBookmarkLookup.reset();
        model_->notice = "Bookmark request cancelled";
        return true;
      }
      if (!key || key->key != InputKey::F10)
        return true;
    }

    if (chrome_->chooserOpened()) {
      if (auto handled = chrome_->bookmarks->input(app, event); !handled)
        return std::unexpected(handled.error());
      else if (*handled)
        return true;
      keys_->reset();

      const auto *settingsKey = std::get_if<KeyEvent>(&event);

      if (chrome_->settingsDialog.opened().value_or(false) && settingsKey &&
          settingsKey->action != KeyAction::RELEASE && !settingsKey->modifiers.shift && !settingsKey->modifiers.alt &&
          !settingsKey->modifiers.control && !settingsKey->modifiers.super &&
          (settingsKey->key == InputKey::UP || settingsKey->key == InputKey::DOWN)) {
        const auto focused = app.router().focused();

        if (!focused) {
          return std::unexpected(focused.error());
        }

        // The router confines recovered focus to the top modal. Sibling dialogs
        // keep their own arrow semantics even while Settings remains open.
        if (*focused == Node<Widget>{}) {
          return managed_.input(app, event);
        }

        const auto inSettings = app.tree().contains(chrome_->settingsDialog.node(), *focused);

        if (!inSettings) {
          return std::unexpected(inSettings.error());
        }

        if (*inSettings) {
          auto traversal = *settingsKey;

          traversal.key = InputKey::TAB;
          traversal.modifiers.shift = settingsKey->key == InputKey::UP;

          const auto routed = app.router().dispatch(traversal);

          if (!routed) {
            return std::unexpected(routed.error());
          }

          return true;
        }
      }

      if (const auto *key = std::get_if<KeyEvent>(&event); key && key->action != KeyAction::RELEASE &&
                                                           key->key == InputKey::F10 && !key->modifiers.alt &&
                                                           !key->modifiers.control && !key->modifiers.super) {
        if (command_)
          command_("quit");
        return true;
      }

      if (chrome_->documentLinks.opened().value_or(false)) {
        if (const auto *key = std::get_if<KeyEvent>(&event); key && key->action != KeyAction::RELEASE &&
                                                             !key->modifiers.alt && !key->modifiers.control &&
                                                             !key->modifiers.super && !key->modifiers.shift) {
          if (key->key == InputKey::ESCAPE) {
            ReadingModel::require(chrome_->documentLinks.dismiss().result(), "Could not close link addresses.");
            return true;
          }
          if (key->key == InputKey::UP || key->key == InputKey::DOWN) {
            chrome_->stepDocumentLink(key->key == InputKey::UP ? -1 : 1);
            return true;
          }
        }
      }

      if (chrome_->renameDialog.opened().value_or(false)) {
        if (const auto *key = std::get_if<KeyEvent>(&event); key && key->action != KeyAction::RELEASE &&
                                                             key->key == InputKey::ESCAPE && !key->modifiers.alt &&
                                                             !key->modifiers.control && !key->modifiers.super) {
          ReadingModel::require(chrome_->renameDialog.dismiss().result(), "Could not cancel Rename.");

          return true;
        }
      }

      if (chrome_->documentInfo.opened().value_or(false)) {
        if (const auto *key = std::get_if<KeyEvent>(&event); key && key->action != KeyAction::RELEASE &&
                                                             key->key == InputKey::ESCAPE && !key->modifiers.alt &&
                                                             !key->modifiers.control && !key->modifiers.super) {
          ReadingModel::require(chrome_->documentInfo.dismiss().result(), "Could not close document information.");
          return true;
        }
      }

      if (chrome_->appearanceRequested || model_->resumeBookChooser || model_->resumeFolderChooser)
        return true;

      // Keep the selected row and viewport together: a generic scroll-only
      // page/wheel event can otherwise leave Enter targeting an invisible row.
      if (chrome_->textEncodingChooser.opened().value_or(false)) {
        const auto focused = app.router().focused();
        const auto *key = std::get_if<KeyEvent>(&event);
        const auto *mouse = std::get_if<MouseInputEvent>(&event);
        const bool page = key && focused && *focused == chrome_->encodingMenu.node() &&
                          key->action != KeyAction::RELEASE && !key->modifiers.alt && !key->modifiers.control &&
                          !key->modifiers.super && (key->key == InputKey::PAGE_UP || key->key == InputKey::PAGE_DOWN);
        const bool wheel = mouse && mouse->action == MouseAction::SCROLL &&
                           (mouse->button == MouseButton::WHEEL_UP || mouse->button == MouseButton::WHEEL_DOWN);

        if (page || wheel) {
          if (wheel) {
            if (auto result = chrome_->encodingMenu.focus(); !result)
              return std::unexpected(TreeError::CALLBACK_FAILED);
          }

          if (chrome_->encodingMenuResetPending) {
            chrome_->encodingMenuResetPending = false;
            auto reset = routeEncodingInput(app, KeyEvent{.key = InputKey::HOME});

            if (!reset)
              return reset;
          }

          const bool forward = page ? key->key == InputKey::PAGE_DOWN : mouse->button == MouseButton::WHEEL_DOWN;
          constexpr int ENCODING_PAGE_STEPS = 8;
          constexpr int ENCODING_WHEEL_STEPS = 3;
          const int steps = page ? ENCODING_PAGE_STEPS : ENCODING_WHEEL_STEPS;

          for (int step = 0; step < steps; ++step) {
            auto result = routeEncodingInput(app, KeyEvent{.key = forward ? InputKey::DOWN : InputKey::UP});

            if (!result)
              return result;
          }

          return true;
        }

        if (key && key->key == InputKey::TAB && key->action != KeyAction::RELEASE) {
          auto moved = routeEncodingInput(app, event);

          if (!moved)
            return moved;

          const auto after = app.router().focused();
          if (chrome_->encodingMenuResetPending && after && *after == chrome_->encodingMenu.node()) {
            chrome_->encodingMenuResetPending = false;
            auto reset = routeEncodingInput(app, KeyEvent{.key = InputKey::HOME});

            if (!reset)
              return reset;
          }

          return moved;
        }
      }
      return managed_.input(app, event);
    }
    const auto focused = app.router().focused();
    if (model_->libraryVisible && model_->opdsVisible && !model_->cardVisible && !chrome_->commandsVisible() &&
        focused) {
      const auto *key = std::get_if<KeyEvent>(&event);
      const bool editor = *focused == chrome_->opdsSearch.node() || *focused == chrome_->opdsName.node() ||
                          *focused == chrome_->opdsUrl.node();
      const bool results = *focused == chrome_->libraryPane.node();

      if (key && key->action != KeyAction::RELEASE && !key->modifiers.alt && !key->modifiers.control &&
          !key->modifiers.super) {
        const bool arrow = !key->modifiers.shift && !editor && !results &&
                           (key->key == InputKey::UP || key->key == InputKey::DOWN || key->key == InputKey::LEFT ||
                            key->key == InputKey::RIGHT);

        if (key->key == InputKey::TAB || arrow) {
          const bool reverse =
            key->key == InputKey::TAB ? key->modifiers.shift : key->key == InputKey::UP || key->key == InputKey::LEFT;
          auto moved = chrome_->moveOpdsFocus(app, reverse);

          if (!moved || *moved) {
            keys_->reset();

            return moved;
          }
        }

        if (key->key == InputKey::ESCAPE && !results && !model_->catalogueEditor) {
          ReadingModel::require(chrome_->libraryPane.focus(), "Could not return to OPDS results.");
          keys_->reset();

          return true;
        }
      }
    }

    const bool bookFocus = focused && (*focused == pane_.node() ||
                                       (model_->csv && app.tree().contains(pane_.node(), *focused).value_or(false)));
    const bool cardFocus =
      model_->cardVisible && focused && (*focused == chrome_->cardText.node() || *focused == chrome_->cardCover.node());
    if (const auto *key = std::get_if<KeyEvent>(&event); key && key->action != KeyAction::RELEASE &&
                                                         key->key == InputKey::ESCAPE && !key->modifiers.alt &&
                                                         !key->modifiers.control && !key->modifiers.super) {
      if (model_->pathEditor) {
        model_->notice.clear();
        chrome_->read(app);
        ReadingModel::require(model_->fullPageContents() ? chrome_->contentsPane.focus() : pane_.focus(),
                              "Could not return from book path.");
        return true;
      }
      if (model_->libraryVisible && !model_->cardVisible && model_->opdsVisible && model_->catalogueEditor) {
        model_->catalogueEditor = false;
        model_->catalogueSavePending = false;
        chrome_->layout(app, keySize_);
        ReadingModel::require(chrome_->libraryPane.focus(), "Could not return to catalogues.");
        return true;
      }
      if (model_->libraryVisible && !model_->cardVisible && !model_->opdsVisible && model_->folderControls) {
        model_->folderControls = false;
        chrome_->layout(app, keySize_);
        ReadingModel::require(chrome_->libraryPane.focus(), "Could not return to library.");
        return true;
      }
      if (model_->resumeSearch && search_->input(event))
        return true;
      if (model_->resumeBoundedSearch && boundedSearch_->input(event))
        return true;
      if (chrome_->commandsVisible()) {
        chrome_->toggle(app);
        return true;
      }
    }
    if (model_->cardVisible) {
      if (const auto *key = std::get_if<KeyEvent>(&event); key && key->action != KeyAction::RELEASE &&
                                                           key->key == InputKey::ESCAPE && !key->modifiers.alt &&
                                                           !key->modifiers.control) {
        chrome_->closeBookDetails(app);
        return true;
      }
    }
    const bool listFocus =
      focused && (*focused == chrome_->contentsPane.node() || *focused == chrome_->recentPane.node() ||
                  *focused == chrome_->libraryPane.node() ||
                  app.tree().contains(chrome_->commandScroll.node(), *focused).value_or(false));
    if (bookFocus && model_->hasTables && !model_->csv && !model_->textFile && !model_->comic) {
      if (const auto *key = std::get_if<KeyEvent>(&event);
          key && key->action != KeyAction::RELEASE && key->modifiers.alt && !key->modifiers.control &&
          (key->key == InputKey::LEFT || key->key == InputKey::RIGHT)) {
        const auto status =
          require(mixedDocumentViewStatus(app.tree(), pane_.text.node()), "Could not inspect visible table columns.");

        if (const auto &table = status.table) {
          const auto previous = model_->tableFirstColumn;

          model_->tableFirstColumn = static_cast<std::size_t>(table->firstColumn);

          if (key->key == InputKey::LEFT && model_->tableFirstColumn) {
            --model_->tableFirstColumn;
          } else if (key->key == InputKey::RIGHT && model_->tableFirstColumn + 1 < table->totalColumns) {
            ++model_->tableFirstColumn;
          }

          if (previous != model_->tableFirstColumn) {
            model_->pendingReveal = require(model_->sdk->anchor(static_cast<std::size_t>(table->block.value - 1), 0),
                                            "Could not retain the current table row.");
            model_->dirty = true;
          }

          return true;
        }
      }
    }

    if (bookFocus && model_->csv) {
      const auto *key = std::get_if<KeyEvent>(&event);
      const auto *text = std::get_if<TextInputEvent>(&event);

      if (text && (text->scalar == U'[' || text->scalar == U']') && pane_.csv->input(app, event))
        return true;

      if (key &&
          (key->key == InputKey::LEFT || key->key == InputKey::RIGHT ||
           (key->key == InputKey::CHARACTER && (key->scalar == U'[' || key->scalar == U']'))) &&
          pane_.csv->input(app, event))
        return true;
    }

    if (model_->sourceView() && (!model_->sourceWrapEnabled() || boundedWrap_ == false) && focused &&
        *focused == pane_.bounded.node()) {
      if (const auto *key = std::get_if<KeyEvent>(&event);
          key && key->action != KeyAction::RELEASE && !key->modifiers.alt && !key->modifiers.control &&
          !key->modifiers.shift && !key->modifiers.super &&
          (key->key == InputKey::LEFT || key->key == InputKey::RIGHT)) {
        keys_->reset();
        if (!boundedBindingReady(*model_, pane_.bounded) || boundedWrap_ != model_->sourceWrapEnabled() ||
            appliedSourceWidth_ != model_->viewOptions.sourceWidth || !flushBoundedRestore(*model_, pane_.bounded)) {
          model_->notice.assign(bounded_ui::BUSY_NOTICE);
          return true;
        }
        return managed_.input(app, event);
      }
    }

    const auto context = bookFocus || cardFocus ? KeymapContext::READING
                         : listFocus            ? KeymapContext::LIST
                                                : KeymapContext::GLOBAL;

    const auto focusNode = focused.value_or(Node<Widget>{});

    const auto *keyInput = std::get_if<KeyEvent>(&event);

    if (keyFocus_ != focusNode || keyGeneration_ != model_->bookGeneration ||
        (keyInput && keyInput->key == InputKey::TAB && !keyInput->modifiers.control && !keyInput->modifiers.alt &&
         !keyInput->modifiers.super)) {
      keys_->reset();
      keyFocus_ = focusNode;
      keyGeneration_ = model_->bookGeneration;
    }

    const auto matched = keys_->feed(event, context);

    if (matched.consumed) {
      if (!matched.command.empty()) {
        if (bookFocus && model_->csv && pane_.csv->command(app, matched.command))
          return true;

        if (cardFocus) {
          if (matched.command == "scroll-page") {
            if (auto result = app.router().dispatch(KeyEvent{.key = InputKey::PAGE_DOWN}); !result)
              return std::unexpected(result.error());
            return true;
          }
          if (matched.command == "follow") {
            if (command_)
              command_("book-card-open");
            return true;
          }
          if (const auto key = listCommandKey(matched.command)) {
            if (auto result = app.router().dispatch(KeyEvent{.key = *key}); !result)
              return std::unexpected(result.error());
            return true;
          }
        }
        if (listFocus) {
          if (const auto key = listCommandKey(matched.command)) {
            if (auto result = app.router().dispatch(KeyEvent{.key = *key}); !result)
              return std::unexpected(result.error());

            return true;
          }
        }

        if (command_) {
          command_(matched.command);
        } else if (bookFocus) {
          navigateBook(matched.command);
        }
      }

      return true;
    }

    if (search_->input(event))
      return true;
    if (boundedSearch_->input(event))
      return true;

    // Navigation keys are owned by the active keymap, including unbound ones.
    // Do not let a view's built-in defaults resurrect a removed binding.
    if ((bookFocus || listFocus || cardFocus) && navigationKey(event)) {
      return true;
    }

    if (const auto *mouse = std::get_if<MouseInputEvent>(&event);
        mouse && readingBounds_.contains({mouse->column, mouse->row}) && mouse->action == MouseAction::SCROLL &&
        (mouse->button == MouseButton::WHEEL_UP || mouse->button == MouseButton::WHEEL_DOWN)) {
      if (model_->csv)
        return pane_.csv->input(app, event);

      wheel_ += mouse->wheelDelta * model_->wheelLines() * (mouse->button == MouseButton::WHEEL_UP ? -1 : 1);
      const auto rows = static_cast<long long>(std::clamp(wheel_, -4096.0, 4096.0));
      wheel_ -= static_cast<double>(rows);
      if (rows) {
        if (model_->textFile)
          (void)boundedMove(*model_, pane_.bounded, rows);
        else
          model_->move(rows);
      }
      return true;
    }

    if (const auto *key = std::get_if<KeyEvent>(&event);
        key && key->action != KeyAction::RELEASE && key->key == InputKey::ESCAPE && !model_->notice.empty())
      model_->notice.clear();
    return managed_.input(app, event);
  }

  bool usesPreparedLayout() const noexcept override {
    return true;
  }

  bool usesGeometrySnapshot() const noexcept override {
    return true;
  }

  bool requiresPointerMotion() const noexcept override {
    return managed_.requiresPointerMotion();
  }

  bool requiresBackgroundExecutor() const noexcept override {
    return true;
  }

  std::expected<void, TreeError> prepareViews(Application &app, const LayoutSnapshot &snapshot) override {
    const auto reading = snapshot.geometry(pane_.node());

    if (!reading) {
      return std::unexpected(reading.error());
    }

    const auto bounds = reading->visible ? reading->geometry.surface.intersection(reading->geometry.clip) : CellRect{};

    if (bounds.size() != readingBounds_.size()) {
      if (model_->textFile && !readingBounds_.empty() && !bounds.empty() &&
          model_->boundedSourceGeneration == model_->bookGeneration &&
          model_->boundedSourceNode == pane_.bounded.node() && !model_->pendingSourceSeek) {
        const auto state =
          require(documentViewStatus(app.tree(), pane_.bounded.node()), "Could not retain the bounded resize anchor.");

        if (state.finalEnd && !state.preparing) {
          // Native End remains a tail intent across reflow. Reader retains the
          // accepted leftmost byte when a narrow window changes spread capacity.
          model_->pendingSourceSeek = state.byteOffset;
          (void)boundedSeek(*model_, pane_.bounded, state.byteOffset);
        }
      }

      model_->comicScroll.clear();
      model_->comicReady = false;
    }

    const bool tableWidthChanged = bounds.size().width != readingBounds_.size().width;

    readingBounds_ = bounds;

    if (tableWidthChanged && model_->hasTables && !model_->textFile && !model_->comic) {
      model_->dirty = true;
      service(app);
    }

    model_->pageRows = static_cast<std::size_t>(std::max(1, readingBounds_.size().height));

    if (updateFixedPresentation()) {
      // Cold source replacement precedes the binding's worker admission. A narrow
      // initial window therefore never decodes an unused second page.
      service(app);
    }

    if (auto result = managed_.prepareViews(app, snapshot); !result)
      return result;
    textNavigationQueued_ = false;
    serviceTextPageIntent(app);
    if (auto result = prepareReadingDivider(app, snapshot); !result)
      return result;
    if (auto result = chrome_->revealSelection(app, snapshot); !result)
      return result;
    search_->validate();

    if (auto prepared = chrome_->bookmarks->prepare(app, snapshot); !prepared)
      return prepared;

    for (const auto node : {chrome_->recentPane.node(), chrome_->contentsPane.node(), chrome_->libraryPane.node()}) {
      if (node == Node<ContentsPane>{})
        continue;
      const auto geometry = snapshot.geometry(node);
      if (!geometry)
        return std::unexpected(geometry.error());
      if (geometry->visible) {
        if (auto result = app.tree().edit(node,
                                          [&](ContentsPane &view) {
                                            view.prepare(geometry->geometry, app.widthPolicy());
                                          });
            !result)
          return result;
      }
    }

    const auto cardGeometry = snapshot.geometry(chrome_->cardContainer.node());
    if (!cardGeometry)
      return std::unexpected(cardGeometry.error());
    if (model_->cardVisible && cardGeometry->visible)
      model_->preparedCard = model_->cardState;
    return {};
  }

  std::expected<void, TreeError> completedLayout(Application &app) override {
    auto result = managed_.completedLayout(app);

    if (!result)
      return result;

    chrome_->restoreDialogs();

    return chrome_->bookmarks->completedLayout(app);
  }

  std::expected<void, TreeError> afterDispatch(Application &app) override try {
    chrome_->serviceInput(app);
    if (chrome_->encodingResetPending && chrome_->textEncodingChooser.opened().value_or(false)) {
      chrome_->encodingResetPending = false;
      chrome_->encodingMenuResetPending = true;
      if (auto result = chrome_->encodingPreferredButton.focus(); !result)
        return std::unexpected(TreeError::CALLBACK_FAILED);
    }
    synchronize(app);
    search_->service();
    boundedSearch_->service();
    service(app);
    model_->saveThemePreference();
    model_->save();
    if (chrome_->bookHeading.node() != Node<Label>{}) {
      std::string heading = model_->libraryVisible ? (model_->opdsVisible                   ? "OPDS"
                                                      : model_->libraryQuery.downloadedOnly ? "Downloaded books"
                                                                                            : "Library")
                                                   : model_->document->title;
      if (!model_->libraryVisible && !model_->sourcePath().empty()) {
        const auto filename = pathText(model_->sourcePath().filename());
        heading = heading.empty() || heading == filename ? filename : filename + " — " + heading;
        if (model_->document->format == BookFormat::MARKDOWN)
          heading += model_->textFile ? " [Source]" : " [Reading]";
      }
      if (!model_->libraryVisible && !model_->sourcePath().empty() && keySize_.width > 0) {
        const auto available = std::max(8, keySize_.width - 16);
        const auto measured =
          require(GraphemeText::from(sanitizeText(heading), app.widthPolicy()), "Could not measure document heading.");
        if (measured.measure() > available) {
          auto identity = sanitizeText(pathText(model_->sourcePath().filename()));
          std::string suffix;
          const auto title = sanitizeText(model_->document->title);
          const auto stem = sanitizeText(pathText(model_->sourcePath().stem()));

          if (!title.empty() && title != identity && title != stem) {
            identity = title;
            const auto extension = sanitizeText(pathText(model_->sourcePath().extension()));

            if (!extension.empty())
              suffix = " " + extension;
          } else {
            suffix = sanitizeText(pathText(model_->sourcePath().extension()));

            if (!suffix.empty())
              identity.resize(identity.size() - suffix.size());
          }

          if (model_->document->format == BookFormat::MARKDOWN)
            suffix += model_->textFile ? " [Source]" : " [Reading]";

          const auto ending =
            require(GraphemeText::from(suffix, app.widthPolicy()), "Could not measure heading suffix.");
          const auto base =
            require(GraphemeText::from(identity, app.widthPolicy()), "Could not measure document identity.");
          const auto marker = require(GraphemeText::from("…", app.widthPolicy()), "Could not measure heading marker.");

          // Reserve identity cells even for unusually long extensions; complete values remain in Document info.
          const auto endingPrefix = ending.clipPrefix(std::max(0, available - 2));
          const auto endingCells = std::min<int>(ending.measure(), std::max(0, available - 2));
          const auto identityCells = available - endingCells;

          suffix = std::string(ending.bytes().substr(0, endingPrefix.byte_end));

          if (base.measure() > identityCells) {
            const auto prefix = base.clipPrefix(std::max(0, identityCells - static_cast<int>(marker.measure())));

            identity = std::string(base.bytes().substr(0, prefix.byte_end)) + "…";
          }

          heading = identity + suffix;
        }
      }
      require(chrome_->bookHeading.text().set(sanitizeText(heading)).result(), "Could not update book heading.");
    }
    if (chrome_->settingsTheme.node() != Node<Label>{}) {
      require(chrome_->settingsTheme.text().set("Theme: " + std::string(themeModeName(model_->themeMode))).result(),
              "Could not update the appearance setting.");
    }

    if (chrome_->settingsKeymap.node() != Node<Label>{}) {
      require(
        chrome_->settingsKeymap.text().set("Keymap: " + std::string(keymapProfileName(keys_->profile()))).result(),
        "Could not update the keymap setting.");
    }

    if (chrome_->settingsLayout.node() != Node<Label>{}) {
      bool narrow{};

      if (model_->textFile) {
        const auto state =
          require(documentViewStatus(app.tree(), pane_.bounded.node()), "Could not inspect bounded layout status.");
        const auto minimum = 2 * READING_VIEW.minColumnCells + READING_VIEW.columnGapCells;

        narrow =
          !model_->sourceView() && model_->pageLayout == PageLayout::TWO_PAGES &&
          ((state.effectiveColumnCount == 1 && state.rowsPerColumn > 0) ||
           (state.effectiveColumnCount == 0 && !readingBounds_.empty() && readingBounds_.size().width < minimum));
      } else {
        const auto minimum = 2 * READING_VIEW.minColumnCells + READING_VIEW.columnGapCells + DOCUMENT_FOCUS_GUTTER;

        narrow = model_->pageLayout == PageLayout::TWO_PAGES && !readingBounds_.empty() &&
                 readingBounds_.size().width < minimum;
      }

      const auto label = model_->pageLayout == PageLayout::ONE_PAGE ? "Pages: One page"
                         : narrow                                   ? "Pages: Two (one in this window)"
                                                                    : "Pages: Two pages";

      require(chrome_->settingsLayout.text().set(label).result(), "Could not update the reading layout setting.");
    }

    if (chrome_->settingsReadingWidth.node() != Node<Label>{}) {
      require(chrome_->settingsReadingWidth.text()
                .set(model_->viewOptions.readingWidth == ReadingWidthMode::COLUMN ? "Reading width: Column"
                                                                                  : "Reading width: Full window")
                .result(),
              "Could not update reading width setting.");
      require(chrome_->settingsSourceWidth.text()
                .set(model_->viewOptions.sourceWidth == SourceWidthMode::COLUMN       ? "Source width: Column"
                     : model_->viewOptions.sourceWidth == SourceWidthMode::FULL_WIDTH ? "Source width: Full window"
                                                                                      : "Source width: No wrap")
                .result(),
              "Could not update source width setting.");
    }

    if (chrome_->settingsSourceNumbers.node() != Node<Label>{}) {
      require(chrome_->settingsSourceNumbers.text()
                .set(model_->viewOptions.sourceLineNumbers ? "Source line numbers: On" : "Source line numbers: Off")
                .result(),
              "Could not update source number setting.");
    }

    const auto &bookStyle = model_->bookStyle;
    const auto hyphenationName = [](HyphenationMode mode) -> std::string_view {
      switch (mode) {
      case HyphenationMode::OFF:
        return "Off";
      case HyphenationMode::AUTO:
        return "Auto";
      case HyphenationMode::RUSSIAN:
        return "Russian";
      case HyphenationMode::ENGLISH:
        return "English";
      }
      return "Off";
    };
    const auto setBookSetting = [&](const ui::Ref<Button> &button, std::string text) {
      if (button.node() != Node<Button>{}) {
        require(button.text().set(std::move(text)).result(), "Could not update book style setting.");
      }
    };

    setBookSetting(chrome_->settingsBookStyle, bookStyle.enabled ? "Book style: Book" : "Book style: Compact");
    setBookSetting(chrome_->settingsBookIndent, "First-line indent: " + std::to_string(bookStyle.firstLineCells));
    setBookSetting(chrome_->settingsParagraphGap, "Paragraph gap: " + std::to_string(bookStyle.paragraphGapRows));
    setBookSetting(chrome_->settingsHeadingGap, "Heading gap: " + std::to_string(bookStyle.headingGapRows));
    setBookSetting(chrome_->settingsHyphenation, "Hyphenation: " + std::string(hyphenationName(bookStyle.hyphenation)));
    setBookSetting(chrome_->settingsBookAlignment,
                   "New book alignment: " + std::string(alignmentName(bookStyle.alignment)));

    if (chrome_->settingsFocusMarker.node() != Node<Label>{}) {
      require(chrome_->settingsFocusMarker.text()
                .set(model_->viewOptions.readingFocusMarker ? "Reading focus marker: On" : "Reading focus marker: Off")
                .result(),
              "Could not update focus marker setting.");
    }

#if READER_ENABLE_NATIVE_MATH
    if (chrome_->settingsFormulaFont.node() != Node<Button>{}) {
      require(chrome_->settingsFormulaFont.text()
                .set("Formula: " + std::string(graphicFontName(model_->viewOptions.formulaFont)))
                .result(),
              "Could not update formula font setting.");
    }
#endif
#if READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
    if (chrome_->settingsLabelFont.node() != Node<Button>{}) {
      require(chrome_->settingsLabelFont.text()
                .set("Labels: " + std::string(graphicFontName(model_->viewOptions.labelFont)))
                .result(),
              "Could not update graphical label font setting.");
    }
#endif

    if (model_->cardVisible) {
      const auto &state = *model_->cardState;
      std::string status = state.busy             ? "Loading optional details..."
                           : state.notice.empty() ? "Book details"
                                                  : state.notice;
      if (model_->cardCoverSdk->hasUnavailableImages())
        status = "Cover unavailable; book details remain readable.";
      if (!model_->cardCoverError.empty())
        status = model_->cardCoverError;
      require(chrome_->cardStatus.text().set(sanitizeText(status)).result(), "Could not update book details status.");
    }
    if (model_->libraryVisible && chrome_->libraryStatus.node() != Node<Label>{}) {
      const auto &state = *model_->libraryState;
      auto status = !model_->notice.empty() ? model_->notice
                    : !state.error.empty()
                      ? state.error
                      : std::format("{} books | {} folders | {} | indexed {} / unchanged {} / errors {} | sort {}",
                                    state.page->total, state.roots.size(),
                                    state.scanning                                                ? "Scanning"
                                    : state.busy                                                  ? "Loading"
                                    : state.progress.cancelled                                    ? "Cancelled"
                                    : !state.progress.complete && !state.progress.message.empty() ? "Incomplete"
                                                                                                  : "Ready",
                                    state.progress.indexed, state.progress.unchanged, state.progress.errors,
                                    librarySortName(model_->libraryQuery.sort));

      if (model_->notice.empty() && state.error.empty() && !state.busy && !state.progress.complete &&
          !state.progress.message.empty()) {
        status += " | " + state.progress.message;
      }

      if (!model_->opdsVisible && model_->notice.empty() && state.error.empty()) {
        const bool pending = state.busy || state.downloadedOnly != model_->libraryQuery.downloadedOnly ||
                             state.queryGeneration != model_->libraryQueryGeneration;

        if (model_->libraryQuery.downloadedOnly) {
          const auto total = state.downloadedOnly == model_->libraryQuery.downloadedOnly ? state.page->total : 0;

          status = std::format("Downloads | {} | {} books | sort {}", pending ? "Loading" : "Ready", total,
                               librarySortName(model_->libraryQuery.sort));
        } else if (state.downloadedOnly != model_->libraryQuery.downloadedOnly) {
          status = "Library | Loading...";
        }
      }

      if (model_->opdsVisible && model_->notice.empty()) {
        const auto &remote = *model_->opdsState;
        status = "OPDS | " + remote.title + " | " +
                 (remote.busy            ? std::string("Loading")
                  : remote.error.empty() ? remote.status
                                         : std::string("Request failed"));
      }
      status = sanitizeText(status);

      if (status != libraryStatus_) {
        require(chrome_->libraryStatus.text().set(status).result(), "Could not update library status.");
        libraryStatus_ = std::move(status);
      }
    }
    auto result = managed_.afterDispatch(app);
    if (!result)
      model_->failureDetail = "Managed after-dispatch error " + std::to_string(static_cast<int>(result.error()));
    return result;
  } catch (const std::exception &error) {
    model_->failureDetail = error.what();
    throw;
  }

  bool hasPendingLayout() const noexcept override {
    return managed_.hasPendingLayout();
  }

  void stop(Application &app) override {
    keys_->reset();
    checkpoint_();
    search_->checkpoint();
    boundedSearch_->checkpoint();
    synchronize(app);
    model_->saveThemePreference();
    model_->save();
    managed_.stop(app);
  }

private:
  std::expected<bool, TreeError> routeEncodingInput(Application &app, const InputEvent &event) {
    auto handled = managed_.input(app, event);

    if (!handled || *handled)
      return handled;

    // Managed input is the pre-router interceptor. Synthesized navigation must
    // also take Application's ordinary fallback to reach the focused control.
    auto routed = app.router().dispatch(event);

    if (!routed)
      return std::unexpected(routed.error());

    return true;
  }

  static std::optional<InputKey> listCommandKey(std::string_view command) {
    if (command == "up")
      return InputKey::UP;
    if (command == "down")
      return InputKey::DOWN;
    if (command == "previous-page")
      return InputKey::PAGE_UP;
    if (command == "next-page")
      return InputKey::PAGE_DOWN;
    if (command == "beginning")
      return InputKey::HOME;
    if (command == "ending")
      return InputKey::END;
    if (command == "follow")
      return InputKey::ENTER;

    return std::nullopt;
  }

  static bool navigationKey(const InputEvent &event) {
    if (const auto *text = std::get_if<TextInputEvent>(&event); text && text->scalar == U' ') {
      return true;
    }

    const auto *key = std::get_if<KeyEvent>(&event);

    return key && key->action != KeyAction::RELEASE &&
           (key->key == InputKey::UP || key->key == InputKey::DOWN || key->key == InputKey::PAGE_UP ||
            key->key == InputKey::PAGE_DOWN || key->key == InputKey::HOME || key->key == InputKey::END ||
            key->key == InputKey::ENTER || key->key == InputKey::F6 ||
            (key->key == InputKey::CHARACTER && key->scalar == U' '));
  }

  void navigateBook(std::string_view command) {
    if (model_->textFile) {
      if (command == "up")
        (void)boundedMove(*model_, pane_.bounded, -1);
      else if (command == "down")
        (void)boundedMove(*model_, pane_.bounded, 1);
      else if (command == "previous-page" || command == "next-page")
        (void)boundedPage(*model_, pane_.bounded, command == "previous-page" ? -1 : 1);
      else if (command == "beginning" || command == "ending")
        (void)boundedEdge(*model_, pane_.bounded, command == "ending");
      else if (command == "scroll-page")
        (void)boundedPage(*model_, pane_.bounded, 1);
      return;
    }

    if (command == "up")
      model_->move(-1);
    else if (command == "down")
      model_->move(1);
    else if (command == "previous-page" || command == "next-page")
      model_->pageBy(command == "previous-page" ? -1 : 1);
    else if (command == "beginning" || command == "ending")
      model_->edge(command == "ending");
    else if (command == "follow")
      model_->activate();
    else if (command == "scroll-page")
      model_->scrollPage();
    else if (command == "zoom-in" || command == "zoom-out") {
      if (model_->comic)
        model_->zoomComic(command == "zoom-in" ? 1 : -1);
    }
  }

  void serviceTextPageIntent(Application &app) {
    if (model_->textFile || !model_->pendingTextPages || model_->comic || model_->fullPageContents() ||
        readingBounds_.empty()) {
      return;
    }

    // This runs after managed preparation has observed this exact allocation.
    // A preserved old frame's dimensions alone cannot qualify it during reflow.
    const auto state =
      require(mixedDocumentViewStatus(app.tree(), pane_.text.node()), "Could not qualify reading page geometry.");
    if (!state.anchor || state.anchor->resource != model_->sdk->source()->resource() ||
        state.anchor->revision != model_->sdk->revision() || state.preparing || state.error ||
        !state.effectiveColumnCount || state.rowsPerColumn != readingBounds_.size().height) {
      return;
    }

    model_->effectiveTextColumns = state.effectiveColumnCount;
    model_->textVisibleRows = static_cast<std::size_t>(std::max(1, state.visibleRowCapacity));
    const auto direction = model_->pendingTextPages > 0 ? 1 : -1;
    require(scrollMixedDocument(managed_, pane_.text.node(), direction * model_->pageStepRows()),
            "Could not advance the reading page.");
    textNavigationQueued_ = true;
    model_->pendingTextPages -= direction;
  }

  template <class T, class E> static T require(std::expected<T, E> value, const char *message) {
    return ReadingModel::require(std::move(value), message);
  }

  static ImageViewportMode pageMode(PageFit fit) {
    return fit == PageFit::PAGE    ? ImageViewportMode::FIT_PAGE
           : fit == PageFit::WIDTH ? ImageViewportMode::FIT_WIDTH
                                   : ImageViewportMode::ACTUAL_SIZE;
  }

  bool currentComicGeometry(const ImageViewportStatus &state) const {
    return state.committed && state.committedResource == std::optional(model_->pageSource->resource()) &&
           state.committedRevision == 1 && !state.preparing && !state.error &&
           state.requestedResource == model_->pageSource->resource() && state.requestedRevision == 1 &&
           state.requested.mode == pageMode(model_->comicView.fit) &&
           state.requested.zoomPercent == model_->comicView.zoomPercent;
  }

  MixedAnchor currentRevision(MixedAnchor anchor) const {
    const auto block = std::visit(
      [](const auto &position) {
        return static_cast<std::size_t>(position.block.value - 1);
      },
      anchor.position);
    const auto *text = std::get_if<MixedTextPosition>(&anchor.position);
    auto fresh =
      require(model_->sdk->anchor(block, text ? text->byteOffset : 0), "Could not remap the reading anchor.");
    if (const auto *old = std::get_if<MixedImagePosition>(&anchor.position)) {
      if (auto *image = std::get_if<MixedImagePosition>(&fresh.position))
        image->fraction = old->fraction;
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
      else if (std::holds_alternative<Paragraph>(model_->document->blocks[block])) {
        // Preserve a generated graphic's logical fraction until worker resolution
        // proves the new visual kind; the canonical document remains a paragraph.
        fresh.position = *old;
      }
#endif
    }
    return fresh;
  }

  bool updateFixedPresentation() {
    if (!model_->comic || readingBounds_.empty()) {
      return false;
    }

    const auto minimum = 2 * READING_VIEW.minColumnCells + READING_VIEW.columnGapCells + DOCUMENT_FOCUS_GUTTER;
    const bool desired = model_->pageLayout == PageLayout::TWO_PAGES && model_->preference.images &&
                         readingBounds_.size().width >= minimum;

    if (desired == model_->fixedSpreadActive &&
        (!desired || model_->pageSourceBackground == model_->palette.background)) {
      return false;
    }

    model_->rebindFixedSpread(desired);

    return true;
  }

  bool updateBookPresentation(Application &app) {
    PortalsDocumentPresentation desired{
      model_->preference.alignment, model_->preference.images, {}, model_->palette, model_->sdk->codeEpoch()};
    if (model_->searchMatch)
      desired.selection = PortalsTextSelection{static_cast<std::size_t>(model_->searchMatch.rowId().value - 1),
                                               model_->searchMatch.begin(), model_->searchMatch.end()};
    desired.formulaFont = model_->viewOptions.formulaFont;
    desired.labelFont = model_->viewOptions.labelFont;
    if (!model_->comic) {
      desired.bookStyle = model_->bookStyle;
    }

    const auto previous = model_->sdk->presentation();
    const auto width = std::max(2, readingBounds_.size().width - DOCUMENT_FOCUS_GUTTER);
    const bool spread = model_->pageLayout == PageLayout::TWO_PAGES &&
                        width >= 2 * READING_VIEW.minColumnCells + READING_VIEW.columnGapCells;

    const auto pageWidth = spread ? (width - READING_VIEW.columnGapCells) / 2 : width;
    const auto allocatedColumns = model_->viewOptions.readingWidth == ReadingWidthMode::FULL_WIDTH
                                    ? pageWidth
                                    : std::min(model_->preference.columns, pageWidth);
    // Hidden reading has no new allocation. Keep its last qualified width
    // instead of replacing the presentation with a synthetic narrow column.
    const auto columnWidth = readingBounds_.empty() ? previous.tableViewportColumns : allocatedColumns;

    if (model_->hasTables || desired.bookStyle) {
      desired.tableViewportColumns = columnWidth;
    }

#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
    // openPortalsTerminal has already established a SIXEL-capable pixel geometry.
    if (model_->document->format == BookFormat::MARKDOWN && model_->comicCell.width > 0 &&
        model_->comicCell.height > 0) {
      const auto pixels = static_cast<std::int64_t>(columnWidth) * model_->comicCell.width;

      desired.graphicViewportWidth = static_cast<int>(std::min<std::int64_t>(pixels, READING_VIEW.imageMaxWidth));
      desired.graphicFontHeight =
        static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(model_->comicCell.height) *
                                                    GRAPHIC_FONT_CELL_NUMERATOR / GRAPHIC_FONT_CELL_DENOMINATOR,
                                                  GRAPHIC_MIN_FONT_HEIGHT, GRAPHIC_MAX_FONT_HEIGHT));
    }
#endif

    if (desired.selection && desired.selection != previous.selection) {
      if (const auto column = tableColumnAt(*model_->document, desired.selection->block, desired.selection->begin)) {
        model_->tableFirstColumn = *column;
      }
    } else if (model_->pendingReveal) {
      if (const auto *position = std::get_if<MixedTextPosition>(&model_->pendingReveal->position);
          position && position->block.value && position->byteOffset) {
        if (const auto column = tableColumnAt(*model_->document, static_cast<std::size_t>(position->block.value - 1),
                                              position->byteOffset)) {
          // Explicit history/bookmark reveals must expose their source column;
          // ordinary row-begin reflow and horizontal paging keep the chosen window.
          model_->tableFirstColumn = *column;
        }
      }
    }

    desired.tableFirstColumn = model_->tableFirstColumn;
    const auto state =
      require(mixedDocumentViewStatus(app.tree(), pane_.text.node()), "Could not inspect book presentation.");
    const auto requested = state.revision;
    if (previous == desired && requested == model_->sdk->revision())
      return true;

    auto withoutSyntaxRefresh = desired;
    withoutSyntaxRefresh.syntaxEpoch = previous.syntaxEpoch;
    const bool syntaxOnlyRefresh = withoutSyntaxRefresh == previous;
    if (syntaxOnlyRefresh && requested == model_->sdk->revision() && (textNavigationQueued_ || state.preparing)) {
      // Highlight availability must not replace a source while its admitted
      // navigation is queued or running: setModel retires that relative intent.
      return true;
    }

    const auto accepted = syntaxOnlyRefresh && state.anchor &&
                              state.anchor->resource == model_->sdk->source()->resource() &&
                              state.anchor->revision == requested
                            ? state.anchor
                            : model_->currentText;
    const auto anchor = model_->pendingReveal ? model_->pendingReveal : accepted;
    if (previous != desired) {
      if (!pendingTextRetention_ || previous.palette != desired.palette)
        pendingTextRetention_ = previous.palette == desired.palette ? MixedDocumentFrameRetention::PRESERVE
                                                                    : MixedDocumentFrameRetention::DISCARD;
      if (auto changed = model_->sdk->setPresentation(desired); !changed) {
        model_->notice = bounded_ui::BUSY_NOTICE;
        return false;
      }
    }
    const auto bound =
      setMixedDocumentModel(managed_, pane_.text.node(), model_->sdk->source(), model_->sdk->revision(),
                            pendingTextRetention_.value_or(MixedDocumentFrameRetention::PRESERVE));
    if (!bound) {
      model_->notice = bounded_ui::BUSY_NOTICE;
      return false;
    }
    pendingTextRetention_.reset();
    if (model_->notice == bounded_ui::BUSY_NOTICE)
      model_->notice.clear();
    if (anchor)
      model_->pendingReveal = currentRevision(*anchor);
    require(app.tree().setVisible(pane_.image.node(), static_cast<bool>(model_->comic) && model_->preference.images),
            "Could not update page visibility.");
    require(app.tree().setVisible(pane_.text.node(), !model_->csv && (!model_->comic || !model_->preference.images)),
            "Could not update text visibility.");
    return true;
  }

  void service(Application &app) {
    if (model_->sdk) {
      if (auto *executor = app.background()) {
        const auto changed = model_->sdk->serviceCode(*executor);
        if (changed && *changed)
          model_->dirty = true;
      }
    }
    if (pane_.csv) {
      const auto changed = pane_.csv->setSource(model_->csv);

      pane_.csv->service(app, std::max(1, readingBounds_.size().width), model_->palette);
      if (model_->pendingTableBookmark && model_->csv) {
        try {
          if (pane_.csv->restoreBookmark(*model_->pendingTableBookmark))
            model_->pendingTableBookmark.reset();
        } catch (const ReaderError &error) {
          model_->pendingTableBookmark.reset();
          model_->notice = "Bookmark not opened: " + std::string(error.what());
        }
      }

      if (changed)
        require(app.tree().setVisible(pane_.csv->body.node(), static_cast<bool>(model_->csv)),
                "Could not arrange the table viewport.");
    }

    if (model_->cardDirty) {
      try {
        model_->rebuildCard();
      } catch (const ReaderError &) {
        chrome_->closeBookDetails(app);
        model_->notice =
          "Book details could not be prepared within the current resource budget. Retry after other work finishes.";
        model_->rebuildCard();
      }
    }
    const auto bindCard = [&](PortalsDocument &source, const ui::Ref<MixedDocumentView> &view, bool &rebind) {
      PortalsDocumentPresentation presentation{Alignment::LEFT, model_->preference.images, {}, model_->palette};
      const auto retention = source.presentation().palette == presentation.palette
                               ? MixedDocumentFrameRetention::PRESERVE
                               : MixedDocumentFrameRetention::DISCARD;
      const bool changed = source.presentation() != presentation;
      if (changed)
        require(source.setPresentation(presentation), "Could not update book details colors.");
      if (changed || rebind) {
        require(setMixedDocumentModel(managed_, view.node(), source.source(), source.revision(), retention),
                "Could not bind book details viewport.");
        rebind = false;
      }
    };
    bindCard(*model_->cardTextSdk, chrome_->cardText, model_->cardTextRebind);
    bindCard(*model_->cardCoverSdk, chrome_->cardCover, model_->cardCoverRebind);
    const auto showBoundedBusy = [&] {
      auto text = require(GraphemeText::from(model_->notice, app.widthPolicy()), "Could not prepare reading status.");
      require(setControlText(app.tree(), pane_.status.node(), std::move(text)), "Could not update reading status.");
      status_ = model_->notice;
    };
    const bool newBook = generation_ != model_->bookGeneration;
    if (newBook) {
      if (chrome_->documentLinks.opened().value_or(false))
        require(chrome_->documentLinks.dismiss().result(), "Could not close the previous book's link addresses.");
      chrome_->documentLinkIndex = 0;
      pendingTextRetention_.reset();
      textNavigationQueued_ = false;
      // Fluent frame sizing belongs to the outer Border. The inner Column must
      // fill that allocation instead of measuring only its one-row status label.
      require(setSizePolicy(app.tree(), pane_.body.node(), DEFAULT_VIEWPORT_POLICY),
              "Could not allocate the reading body.");
      require(setMixedDocumentModel(managed_, pane_.text.node(), model_->sdk->source(), model_->sdk->revision()),
              "Could not bind the book viewport.");
      // Drop the previous source's code policy before any fallible replacement step.
      // A refused later admission can keep readable text, never another file's colors.
      if (!admitBoundedAdmission(*model_, portals::setDocumentCodeSyntax(managed_, pane_.bounded.node(), {}),
                                 "Could not retire the previous bounded source syntax.")) {
        showBoundedBusy();
        return;
      }
      if (model_->textFile) {
        if (!admitBoundedAdmission(*model_, pane_.bounded.setModel(ui::document(model_->textFile->source())),
                                   "Could not bind the bounded text viewport.")) {
          showBoundedBusy();
          return;
        }

        // Physical replacement has succeeded even if the decoder update below
        // cannot yet be admitted. Keep this owner eligible for later release.
        boundedViewActive_ = true;
        const auto encoding = bounded_ui::documentEncoding(model_->textFile->requestedEncoding());
        if (!encoding)
          throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT,
                            "This encoding is not supported by bounded large-file reading.");
        const auto encoded = portals::setDocumentEncoding(managed_, pane_.bounded.node(), *encoding);
        if (!encoded) {
          if (bounded_ui::wouldBlock(encoded.error())) {
            model_->notice.assign(bounded_ui::BUSY_NOTICE);
            showBoundedBusy();
            return;
          }
          throw ReaderError(ErrorCode::IO_ERROR, "Could not configure the bounded text encoding.");
        }
        if (!admitBoundedAdmission(*model_,
                                   portals::setDocumentLanguage(managed_, pane_.bounded.node(),
                                                                model_->boundedCodeProfile ? DocumentLanguage::PLAIN
                                                                                           : model_->boundedLanguage),
                                   "Could not configure bounded source syntax.")) {
          return;
        }

        std::optional<portals::DocumentCodeSyntaxOptions> code;
        if (model_->boundedCodeProfile) {
          code.emplace();
          code->language = model_->boundedCodeProfile;
        }
        if (!admitBoundedAdmission(*model_, portals::setDocumentCodeSyntax(managed_, pane_.bounded.node(), code),
                                   "Could not configure shared source syntax.")) {
          return;
        }
        const auto syntax = code ? portals::DocumentSyntaxPolicy::AUTO : portals::DocumentSyntaxPolicy::PREVIEW;
        if (!admitBoundedAdmission(*model_, portals::setDocumentSyntax(managed_, pane_.bounded.node(), syntax),
                                   "Could not configure source syntax recovery.")) {
          return;
        }

        if (!admitBoundedAdmission(
              *model_, portals::setDocumentLineNumbers(managed_, pane_.bounded.node(), model_->sourceNumbersVisible()),
              "Could not configure bounded source line numbers.")) {
          return;
        }

        boundedNumbers_ = model_->sourceNumbersVisible();
        boundedWrap_.reset();
        boundedViewActive_ = true;
      } else if (boundedViewActive_) {
        if (!admitBoundedAdmission(*model_, pane_.bounded.setModel(model_->boundedDocumentSource()),
                                   "Could not release the bounded text viewport.")) {
          showBoundedBusy();
          return;
        }
        boundedViewActive_ = false;
        if (model_->notice == bounded_ui::BUSY_NOTICE)
          model_->notice.clear();
      }
      require(app.tree().setVisible(pane_.bounded.node(), static_cast<bool>(model_->textFile)),
              "Could not arrange the bounded text viewport.");
      require(app.tree().setVisible(pane_.text.node(), !model_->textFile && !model_->csv &&
                                                         (!model_->comic || !model_->preference.images)),
              "Could not arrange the text viewport.");
      require(app.tree().setVisible(pane_.image.node(),
                                    !model_->textFile && static_cast<bool>(model_->comic) && model_->preference.images),
              "Could not arrange the page viewport.");
      generation_ = model_->bookGeneration;
      model_->boundedSourceNode = model_->textFile ? pane_.bounded.node() : Node<DocumentView>{};
      model_->boundedSourceGeneration = model_->textFile ? generation_ : 0;
      lastDocumentError_.reset();
      lastBoundedDocumentError_.reset();
      wheel_ = 0;
      model_->pageChanged = true;
    }

    if (model_->textFile && boundedNumbers_ != model_->sourceNumbersVisible()) {
      if (!admitBoundedAdmission(*model_,
                                 setDocumentLineNumbers(managed_, pane_.bounded.node(), model_->sourceNumbersVisible()),
                                 "Could not change source line numbers.")) {
        showBoundedBusy();
        return;
      }

      boundedNumbers_ = model_->sourceNumbersVisible();
    }

    if (model_->textFile && (newBook || boundedWrap_ != model_->sourceWrapEnabled())) {
      if (!admitBoundedAdmission(*model_, setDocumentWrap(managed_, pane_.bounded.node(), model_->sourceWrapEnabled()),
                                 "Could not change source wrapping.")) {
        showBoundedBusy();
        return;
      }
      boundedWrap_ = model_->sourceWrapEnabled();
    }

    if (readingFocusMarker_ != model_->viewOptions.readingFocusMarker) {
      require(setMixedDocumentFocusMarker(managed_, pane_.text.node(), model_->viewOptions.readingFocusMarker),
              "Could not change the reading focus marker.");
      readingFocusMarker_ = model_->viewOptions.readingFocusMarker;
    }

    if (newBook || model_->layoutChanged || appliedReadingWidth_ != model_->viewOptions.readingWidth ||
        appliedSourceWidth_ != model_->viewOptions.sourceWidth ||
        appliedBoundedWidth_ != model_->boundedMaximumWidth()) {
      if (!newBook && !model_->textFile && !model_->comic && appliedReadingWidth_ != model_->viewOptions.readingWidth)
        model_->pendingReveal = model_->currentText;
      const auto count =
        static_cast<std::uint8_t>(!model_->sourceView() && model_->pageLayout == PageLayout::TWO_PAGES ? 2 : 1);
      SizePolicy textPolicy = DEFAULT_VIEWPORT_POLICY;

      textPolicy.width.maximum = model_->textFile ? model_->boundedMaximumWidth() : model_->readingMaximumWidth();
      if (model_->textFile) {
        require(setSizePolicy(app.tree(), pane_.bounded.node(), textPolicy),
                "Could not update the bounded reading width.");
        if (boundedSetColumns(*model_, pane_.bounded, count)) {
          model_->layoutChanged = false;
        } else {
          model_->layoutChanged = true;
        }
      } else {
        require(setSizePolicy(app.tree(), pane_.text.node(), textPolicy), "Could not update the reading width.");
        require(setMixedDocumentColumns(managed_, pane_.text.node(), count), "Could not change the reading layout.");
        model_->layoutChanged = false;
      }
      if (!model_->layoutChanged) {
        appliedReadingWidth_ = model_->viewOptions.readingWidth;
        appliedSourceWidth_ = model_->viewOptions.sourceWidth;
        appliedBoundedWidth_ = model_->boundedMaximumWidth();
      }
    }

    if (!model_->textFile && !updateBookPresentation(app)) {
      showBoundedBusy();
      return;
    }
    model_->dirty = false;

    if (!model_->textFile) {
      if (std::exchange(model_->textPageIntentChanged, false)) {
        const auto state = require(mixedDocumentViewStatus(app.tree(), pane_.text.node()),
                                   "Could not inspect the reading page retry state.");
        if (state.error) {
          // Retry only on fresh user input. Keep semantic page intent queued until
          // the failed current allocation has produced its own accepted metrics.
          require(scrollMixedDocument(managed_, pane_.text.node(), 0), "Could not retry the reading page layout.");
        }
        require(app.tree().invalidate(pane_.text.node(), Invalidation::PAINT),
                "Could not schedule the reading page intent.");
      }

      if (model_->pendingSearchJump && model_->searchMatch) {
        model_->pendingTextPages = 0;
        model_->pendingReveal =
          require(model_->sdk->anchor(static_cast<std::size_t>(model_->searchMatch.rowId().value - 1),
                                      model_->searchMatch.begin()),
                  "Could not reveal the search result.");
        model_->pendingSearchJump = false;
      }
      if (model_->selectLink) {
        require(selectMixedDocumentLink(managed_, pane_.text.node(), *model_->selectLink),
                "Could not select the document link.");
        model_->selectLink.reset();
      }
      if (model_->followLink) {
        model_->followLink = false;
        if (const auto target = require(selectedMixedDocumentLink(app.tree(), pane_.text.node()),
                                        "Could not inspect the selected link.")) {
          model_->remember();
          model_->pendingTextPages = 0;
          model_->pendingReveal = *target;
        }
      }
      // Keep the owning reveal until visible geometry can qualify its
      // presentation; a hidden admission can be superseded by the next rebind.
      if (model_->pendingReveal && !model_->comic && !readingBounds_.empty()) {
        require(revealMixedDocument(managed_, pane_.text.node(), currentRevision(*model_->pendingReveal)),
                "Could not reveal the document anchor.");
        model_->pendingReveal.reset();
        textNavigationQueued_ = true;
      }
      if (model_->pendingRows && !model_->comic) {
        require(scrollMixedDocument(managed_, pane_.text.node(), model_->pendingRows),
                "Could not scroll the document.");
        model_->pendingRows = 0;
        textNavigationQueued_ = true;
      }
    }

    if (model_->textFile && model_->pendingSourceSeek) {
      const auto offset = *model_->pendingSourceSeek;
      (void)boundedSeek(*model_, pane_.bounded, offset);
    }
    if (model_->pageChanged) {
      const auto retention = newBook || model_->pageBackgroundChanged ? ImageViewportFrameRetention::DISCARD
                                                                      : ImageViewportFrameRetention::PRESERVE;
      require(setImageViewportSource(managed_, pane_.image.node(), model_->pageSource, 1, retention),
              "Could not bind the page viewport.");
      require(setImageViewportMode(managed_, pane_.image.node(), pageMode(model_->comicView.fit)),
              "Could not restore page fitting.");
      require(setImageViewportZoom(managed_, pane_.image.node(), model_->comicView.zoomPercent),
              "Could not restore page zoom.");
      require(setImageViewportPan(managed_, pane_.image.node(), {model_->comicView.offsetX, model_->comicView.offsetY}),
              "Could not restore page pan.");
      model_->pageChanged = model_->settingsChanged = model_->resetPagePan = model_->pageBackgroundChanged = false;
    } else if (model_->settingsChanged) {
      require(setImageViewportMode(managed_, pane_.image.node(), pageMode(model_->comicView.fit)),
              "Could not change page fitting.");
      require(setImageViewportZoom(managed_, pane_.image.node(), model_->comicView.zoomPercent),
              "Could not change page zoom.");
      if (model_->resetPagePan) {
        require(setImageViewportPan(managed_, pane_.image.node(), {}), "Could not reset the fitted page to its top.");
        model_->resetPagePan = false;
      }
      model_->settingsChanged = false;
    }
    if (model_->pendingPan.x || model_->pendingPan.y) {
      require(panImageViewport(managed_, pane_.image.node(), model_->pendingPan), "Could not pan the page.");
      model_->pendingPan = {};
    }

    const auto textStatus = model_->notice.empty() ? status(app) : model_->notice;
    if (textStatus != status_) {
      const auto changed = pane_.status.text().set(textStatus);
      require(changed.result(), "Could not update reading status.");
      status_ = textStatus;
    }

    // Ack only after text, bounded, CSV and image consumers have retired their old bindings.
    if (model_->suspendedBook && model_->sourcePath().empty() &&
        model_->bookGeneration == model_->suspendedBook->emptyGeneration) {
      model_->detachedSourceGeneration = model_->bookGeneration;
      require(app.tree().invalidate(pane_.node(), Invalidation::PAINT), "Could not advance the file operation.");
    }
  }

  std::string status(Application &app) const {
    if (model_->csv)
      return pane_.csv->status();

    if (model_->comic) {
      const auto state = require(imageViewportStatus(app.tree(), pane_.image.node()), "Could not inspect page status.");
      const bool currentRequest =
        state.requestedResource == model_->pageSource->resource() && state.requestedRevision == 1;
      if (model_->preference.images && currentRequest && state.error) {
        if (model_->fixedSpreadActive && state.error == SourceError::PAGE_TOO_LARGE) {
          return "Two pages exceed page-cache capacity. Choose One page or increase --cache-mib.";
        }

        return std::format("Page preparation failed ({}).", static_cast<int>(*state.error));
      }
      const bool loading = model_->preference.images && currentRequest && state.preparing &&
                           state.committedResource != std::optional(model_->pageSource->resource());
      if (model_->fixedSpreadActive) {
        const auto first = model_->displayedPage(model_->comicPage);
        const auto last = std::min(first + 2, model_->comic->pages().size());

        return std::format("{}pages {}-{}/{} | active {} | {} {}%", loading ? "Loading " : "", first + 1, last,
                           model_->comic->pages().size(), model_->comicPage + 1,
                           model_->comicView.fit == PageFit::PAGE    ? "fit-page"
                           : model_->comicView.fit == PageFit::WIDTH ? "fit-width"
                                                                     : "actual",
                           model_->comicView.zoomPercent);
      }

      return std::format("{}page {}/{} | {} {}% | {}", loading ? "Loading " : "", model_->comicPage + 1,
                         model_->comic->pages().size(),
                         model_->comicView.fit == PageFit::PAGE    ? "fit-page"
                         : model_->comicView.fit == PageFit::WIDTH ? "fit-width"
                                                                   : "actual",
                         model_->comicView.zoomPercent,
                         !model_->preference.images                    ? "images hidden"
                         : model_->comic->format() == BookFormat::PDF  ? "PDF"
                         : model_->comic->format() == BookFormat::DJVU ? "DjVu"
                                                                       : "comic");
    }
    if (model_->textFile) {
      const auto state =
        require(documentViewStatus(app.tree(), pane_.bounded.node()), "Could not inspect bounded text status.");
      bounded_ui::StatusPresentation presentation;
      presentation.format = model_->document->format;
      presentation.requested = model_->textFile->requestedEncoding();
      presentation.layout = model_->document->textLayout;
      presentation.requestedColumns =
        static_cast<std::uint8_t>(!model_->sourceView() && model_->pageLayout == PageLayout::TWO_PAGES ? 2 : 1);
      presentation.status = state;
      return bounded_ui::statusText(presentation);
    }

    const auto position = model_->bookmark();
    const auto block = model_->document->blocks.empty() ? 0 : position.anchor.block + 1;
    std::string encoding;

    if (model_->document->textDecoding) {
      const auto &info = *model_->document->textDecoding;
      const auto origin = info.origin == TextEncodingOrigin::DETECTED         ? "detected"
                          : info.origin == TextEncodingOrigin::BOM            ? "BOM"
                          : info.origin == TextEncodingOrigin::UTF8_VALIDATED ? "validated"
                                                                              : "explicit";

      encoding = std::format(" | {} ({})", textEncodingName(info.encoding), origin);
    }
    if (model_->document->textLayout) {
      const auto &info = *model_->document->textLayout;
      const auto mode = info.mode == TextMode::LITERAL ? "literal" : "reflow";

      encoding += std::format(" | {} ({})", mode, info.automatic ? "auto" : "explicit");
    }
    const auto code = model_->sdk->codeStatus();
    if (code.enabled)
      encoding += code.refining ? " | syntax refining" : code.error ? " | syntax limited" : " | syntax active";
    if (position.textByteOffset) {
      return std::format("block {}/{} | byte {} | {} | reading{}", block, model_->document->blocks.size(),
                         *position.textByteOffset, alignmentName(model_->preference.alignment), encoding);
    }
    return std::format("block {}/{} | image {:.1f}% | {} | reading{}", block, model_->document->blocks.size(),
                       position.anchor.fraction * 100, alignmentName(model_->preference.alignment), encoding);
  }

  void synchronize(Application &app) {
    if (model_->csv)
      return;

    if (generation_ != model_->bookGeneration)
      return;
    if (model_->textFile) {
      const auto state =
        require(documentViewStatus(app.tree(), pane_.bounded.node()), "Could not inspect bounded text status.");
      if (state.byteOffset != model_->currentSourceByte) {
        model_->currentSourceByte = state.byteOffset;
        model_->unsaved = true;
      }
      if (state.effectiveColumnCount) {
        model_->effectiveTextColumns = state.effectiveColumnCount;
        model_->textVisibleRows = static_cast<std::size_t>(std::max(1, state.visibleRowCapacity));
      }
      const std::optional<SourceError> error =
        state.error ? std::optional<SourceError>(state.error->code) : std::optional<SourceError>{};
      if (error && error != lastBoundedDocumentError_) {
        model_->notice = std::format("Document preparation failed ({}).", static_cast<int>(*error));
      }
      lastBoundedDocumentError_ = error;
      return;
    }
    if (!model_->comic) {
      const auto state =
        require(mixedDocumentViewStatus(app.tree(), pane_.text.node()), "Could not inspect document status.");
      if (state.anchor && state.anchor->resource == model_->sdk->source()->resource() &&
          state.anchor->revision == model_->sdk->revision()) {
        if (state.anchor != model_->currentText) {
          model_->currentText = state.anchor;
          model_->unsaved = true;
        }
      }
      if (state.effectiveColumnCount && state.rowsPerColumn == readingBounds_.size().height) {
        model_->effectiveTextColumns = state.effectiveColumnCount;
        model_->textVisibleRows = static_cast<std::size_t>(std::max(1, state.visibleRowCapacity));
      }

      const auto selected =
        require(selectedMixedDocumentLink(app.tree(), pane_.text.node()), "Could not inspect document links.");
      model_->selectedLink = selected ? "selected" : "";
      if (state.error && state.error != lastDocumentError_) {
        model_->notice = std::format("Document preparation failed ({}).", static_cast<int>(*state.error));
      }
      lastDocumentError_ = state.error;
      if (!model_->unavailableImagesWarned && model_->notice.empty() && model_->sdk->hasUnavailableImages()) {
        model_->notice = "Some illustrations could not be decoded; placeholders are shown.";
        model_->unavailableImagesWarned = true;
      }
    } else {
      const auto state = require(imageViewportStatus(app.tree(), pane_.image.node()), "Could not inspect page status.");
      const bool hostPageIntent = model_->pageChanged || model_->settingsChanged || model_->layoutChanged ||
                                  model_->pendingPan.x || model_->pendingPan.y;
      const bool committedCurrent = currentComicGeometry(state);
      model_->comicReady = committedCurrent && !hostPageIntent && !model_->pendingComicFraction;

      if (committedCurrent && !hostPageIntent) {
        const auto &placement = *state.committed;
        const auto maximum = std::max<std::int64_t>(0, placement.scaledExtent.height - placement.crop.height);
        bool restoring{};

        if (!maximum) {
          // A whole page/spread is already visible. Complete readiness now, but
          // retain its logical position for a later layout with a pan range.
          model_->deferredComicFraction = model_->pendingComicFraction.value_or(model_->comicFraction);
          model_->pendingComicFraction.reset();
        } else {
          if (!model_->pendingComicFraction && model_->deferredComicFraction) {
            model_->pendingComicFraction = std::exchange(model_->deferredComicFraction, std::nullopt);
          }
          if (model_->pendingComicFraction) {
            const auto y =
              static_cast<std::int64_t>(std::llround(*model_->pendingComicFraction * static_cast<double>(maximum)));

            if (y != placement.pan.y) {
              require(setImageViewportPan(managed_, pane_.image.node(), {placement.pan.x, y}),
                      "Could not restore page progress.");
              // Retain the requested fraction until its own geometry commits.
              restoring = true;
            } else {
              model_->pendingComicFraction.reset();
              model_->deferredComicFraction.reset();
            }
          }
        }

        model_->comicReady = !restoring;

        if (!restoring) {
          const auto x = static_cast<int>(std::min<std::int64_t>(placement.pan.x, std::numeric_limits<int>::max()));
          const auto y = static_cast<int>(std::min<std::int64_t>(placement.pan.y, std::numeric_limits<int>::max()));
          const auto fraction = maximum ? static_cast<double>(placement.pan.y) / maximum
                                        : model_->deferredComicFraction.value_or(model_->comicFraction);

          if (model_->comicView.offsetX != x || model_->comicView.offsetY != y || model_->comicFraction != fraction) {
            model_->comicView.offsetX = x;
            model_->comicView.offsetY = y;
            model_->comicFraction = fraction;
            model_->unsaved = true;
          }

          model_->comicPlacement = state.committed;
          model_->comicScroll.acceptBoundary();
          model_->drainComicScroll();
        }
      }
    }
  }

  ManagedScene &managed_;
  ReaderPane pane_;
  std::shared_ptr<ReadingModel> model_;
  std::shared_ptr<ReaderChrome> chrome_;
  std::shared_ptr<BookSearch> search_;
  std::shared_ptr<BoundedSearch> boundedSearch_;
  std::function<void()> synchronizeCommands_;
  std::function<void()> checkpoint_;
  ReaderKeymap defaultKeys_;
  ReaderKeymap *keys_{};
  std::function<void(std::string_view)> command_;
  Node<Widget> keyFocus_;
  std::uint64_t keyGeneration_{};
  CellSize keySize_{};
  std::optional<SourceError> lastDocumentError_;
  std::optional<SourceError> lastBoundedDocumentError_;

  std::expected<void, TreeError> prepareReadingDivider(Application &app, const LayoutSnapshot &snapshot) {
    if (pane_.divider.node() == Node<ReadingDivider>{})
      return {};

    const auto decoration = snapshot.geometry(pane_.divider.node());

    if (!decoration)
      return std::unexpected(decoration.error());

    bool show{};
    int bodyRows{};
    const bool textVisible = !model_->csv && (!model_->comic || !model_->preference.images);

    if (!model_->sourceView() && model_->pageLayout == PageLayout::TWO_PAGES && textVisible) {
      const Node<Widget> node = model_->textFile ? Node<Widget>(pane_.bounded.node()) : Node<Widget>(pane_.text.node());
      const auto source = snapshot.geometry(node);

      if (!source)
        return std::unexpected(source.error());

      auto viewport = source->visible ? source->geometry.surface : CellRect{};

      if (model_->textFile && source->visible) {
        if (!source->scrollArea)
          return std::unexpected(TreeError::INVALID_GEOMETRY);

        const auto &placement = source->scrollArea->placement;
        const auto origin = source->geometry.surface.origin();
        const auto inner = CellRect::from(
          {origin.x + placement.viewportOrigin.x, origin.y + placement.viewportOrigin.y}, placement.viewport);

        if (!inner)
          return std::unexpected(TreeError::INVALID_GEOMETRY);

        viewport = *inner;
      }

      std::uint8_t columns{};
      int rows{};
      bool preparing{}, failed{};

      if (model_->textFile) {
        const auto status = documentViewStatus(app.tree(), pane_.bounded.node());

        if (!status)
          return std::unexpected(status.error());

        columns = status->effectiveColumnCount;
        rows = status->rowsPerColumn;
        preparing = status->preparing;
        failed = status->error.has_value();
      } else {
        const auto status = mixedDocumentViewStatus(app.tree(), pane_.text.node());

        if (!status)
          return std::unexpected(status.error());

        columns = status->effectiveColumnCount;
        rows = status->rowsPerColumn;
        preparing = status->preparing;
        failed = status->error.has_value();
      }

      auto style = paperStyle(model_->palette);

      style.foreground = model_->palette.muted;

      std::expected<bool, TreeError> prepared;

      if (auto result = app.tree().edit(pane_.divider.node(),
                                        [&](ReadingDivider &divider) {
                                          prepared = divider.prepare(viewport, columns, rows, preparing, failed, style,
                                                                     app.widthPolicy());
                                        });
          !result)
        return result;

      if (!prepared)
        return std::unexpected(prepared.error());

      show = *prepared;
      bodyRows = rows;
    } else {
      if (auto result = app.tree().edit(pane_.divider.node(),
                                        [](ReadingDivider &divider) {
                                          divider.reset();
                                        });
          !result)
        return result;
    }

    if (show && decoration->geometry.surface.size().height != bodyRows) {
      const SizePolicy policy{.width = {.preferred = 1, .maximum = 1, .mode = SizeMode::FIXED},
                              .height = {.preferred = bodyRows, .maximum = bodyRows, .mode = SizeMode::FIXED}};

      if (auto result = setSizePolicy(app.tree(), pane_.divider.node(), policy); !result)
        return result;
    }

    if (decoration->visible != show)
      return app.tree().setVisible(pane_.divider.node(), show);

    return {};
  }

  CellRect readingBounds_;
  std::uint64_t generation_{};
  std::optional<MixedDocumentFrameRetention> pendingTextRetention_;
  bool textNavigationQueued_{};
  bool boundedViewActive_{};
  std::optional<bool> boundedNumbers_, boundedWrap_, readingFocusMarker_;
  std::optional<ReadingWidthMode> appliedReadingWidth_;
  std::optional<SourceWidthMode> appliedSourceWidth_;
  std::optional<int> appliedBoundedWidth_;
  double wheel_{};
  std::string status_;
  std::string libraryStatus_;
};
} // namespace

namespace {
bool reopenForGeometryChange(const TerminalError &error) {
  return error.kind == TerminalErrorKind::INPUT_PROTOCOL && error.native_code == 0 && error.restoration_code == 0 &&
         error.protocol_issue == TerminalProtocolIssue::RASTER_GEOMETRY_CHANGED;
}

bool reopenForGeometryChange(const ManagedError &error) {
  const auto *runner = std::get_if<ApplicationError>(&error.cause);
  if (error.phase != ManagedPhase::RUN || error.cleanup || !runner || runner->restoration ||
      (error.application && error.application->restoration)) {
    return false;
  }

  const auto *terminal = std::get_if<TerminalError>(&runner->cause);

  return terminal && reopenForGeometryChange(*terminal);
}

std::string applicationFailureText(const ApplicationError &error) {
  auto detail = std::visit(
    [](const auto &cause) -> std::string {
      using Cause = std::decay_t<decltype(cause)>;

      if constexpr (std::same_as<Cause, TerminalError>) {
        return std::format("terminal error {}, native {}, protocol {}", static_cast<int>(cause.kind), cause.native_code,
                           static_cast<int>(cause.protocol_issue));
      } else if constexpr (std::is_enum_v<Cause>) {
        return std::format("component error {}", static_cast<int>(cause));
      } else if constexpr (requires { cause.kind; }) {
        return std::format("component error {}", static_cast<int>(cause.kind));
      } else {
        return "component failure";
      }
    },
    error.cause);

  if (error.restoration) {
    detail += std::format(", restoration error {}, native {}", static_cast<int>(error.restoration->kind),
                          error.restoration->native_code);
  }

  return std::format("runner phase {}, {}", static_cast<int>(error.phase), detail);
}

std::string managedFailureText(const ManagedError &error) {
  auto detail = std::visit(
    [](const auto &cause) -> std::string {
      using Cause = std::decay_t<decltype(cause)>;

      if constexpr (std::same_as<Cause, ApplicationError>) {
        return applicationFailureText(cause);
      } else if constexpr (std::is_enum_v<Cause>) {
        return std::format("component error {}", static_cast<int>(cause));
      } else {
        return std::format("style error {}, line {}, column {}", static_cast<int>(cause.cause), cause.line,
                           cause.column);
      }
    },
    error.cause);

  if (error.application && !std::holds_alternative<ApplicationError>(error.cause)) {
    detail += std::format(", {}", applicationFailureText(*error.application));
  }

  if (error.cleanup) {
    detail += std::format(", cleanup error {}", static_cast<int>(*error.cleanup));
  }

  if (error.source) {
    detail += std::format(", source error {}", static_cast<int>(*error.source));
  }

  if (error.operation) {
    detail += std::format(", operation {}", error.operation);
  }

  if (error.registrationOrigin) {
    detail += std::format(", registration line {}", error.registrationOrigin->line());
  }

  return std::format("Reader session failed (managed phase {}, {}).", static_cast<int>(error.phase), detail);
}

struct KeymapSelection {
  ReaderKeymap keys;
  std::filesystem::path file;
  std::filesystem::path choice;
  std::filesystem::path implicitFile;
  KeymapProfile profile{KeymapProfile::STANDARD};
  bool implicit{};

  explicit KeymapSelection(const ReaderOptions &options) : profile(options.keymap.value_or(KeymapProfile::STANDARD)) {
    if (options.keymap && !options.keymapFile.empty()) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Use either --keymap or --keymap-file");
    }

    file = options.keymapFile;

    if (options.state) {
      const auto directory = PositionStore(options.stateDirectory).directory();
      choice = directory / "keymap-selection.xml";

      if (file.empty() && !options.keymap) {
        implicitFile = directory / "keymap.xml";
        implicit = true;
      }
    }
  }

  void reload(ReadingModel &model, bool announce = true) {
    try {
      auto source = file;

      if (source.empty() && implicit) {
        std::error_code error;
        const auto chosen = std::filesystem::exists(choice, error);

        if (error) {
          throw ReaderError(ErrorCode::IO_ERROR, "Cannot inspect saved keymap selection");
        }

        if (chosen) {
          source = choice;
        } else if (std::filesystem::exists(implicitFile, error)) {
          source = implicitFile;
        }

        if (error) {
          throw ReaderError(ErrorCode::IO_ERROR, "Cannot inspect keymap.xml");
        }
      }

      auto candidate = source.empty() ? ReaderKeymap(profile) : ReaderKeymap::load(source);

      keys = std::move(candidate);

      if (announce) {
        model.notice = "Keymap: " + std::string(keymapProfileName(keys.profile()));
      }
    } catch (const ReaderError &error) {
      keys = ReaderKeymap(KeymapProfile::STANDARD);
      model.notice = std::string("Keymap: Standard fallback: ") + error.what();
    }
  }

  void select(KeymapProfile selected, ReadingModel &model) {
    // Build before changing the active map, so allocation errors preserve it.
    ReaderKeymap candidate(selected);

    keys = std::move(candidate);
    profile = selected;
    file.clear();
    implicit = false;
    model.notice = "Keymap: " + std::string(keymapProfileName(selected));

    if (choice.empty()) {
      return;
    }

    try {
      std::error_code error;
      std::filesystem::create_directories(choice.parent_path(), error);

      if (error) {
        throw ReaderError(ErrorCode::IO_ERROR, "Cannot create keymap preferences directory");
      }

      const auto data = "<keymap version=\"1\" profile=\"" + std::string(keymapProfileName(selected)) + "\"/>";

      detail::atomicWrite(choice, data,
                          {"Cannot create temporary keymap selection file",
                           "Cannot allocate temporary keymap selection file",
                           "Cannot write or replace keymap selection file"});
      file = choice;
    } catch (const ReaderError &error) {
      model.notice = "Keymap changed, but preference was not saved: " + std::string(error.what());
    }
  }
};

// Only this UI-owned binding sees nodes; the worker retains a copyable Publisher.
class LibraryBinding {
public:
  LibraryBinding(Application &app, std::shared_ptr<ReadingModel> model, std::shared_ptr<ReaderChrome> chrome)
      : service_(model->library) {
    scope_ = ReadingModel::require(app.scheduler().makeScope(), "Could not scope library delivery.");
    auto connection = ReadingModel::require(
      app.scheduler().connect<LibraryState>(
        scope_,
        [model, chrome, &app](std::shared_ptr<const LibraryState> state) {
          const auto old = model->libraryState;
          std::uint64_t selection{};

          if (model->libraryIndex < old->page->books.size())
            selection = old->page->books[model->libraryIndex].id;

          model->libraryState = std::move(state);
          const auto &current = *model->libraryState;

          if (!current.recoveryNotice.empty() && old->catalogueIdentity.empty() && model->notice.empty()) {
            model->notice = current.recoveryNotice;
          }

          if (model->relocationTicket && (current.failed || current.relocateGeneration == model->relocationTicket)) {
            if (model->inFlightFileMutation) {
              model->completedFileMutation = FileMutationCompletion{
                *model->inFlightFileMutation, current.failed ? current.error : current.relocateError,
                current.failed || current.relocateNeedsRecovery};
            }

            model->inFlightFileMutation.reset();
            model->relocationTicket = 0;
          }

          if (model->completeNamedBookmarkLookup(current))
            chrome->bookmarks->request(model->bookGeneration, pathText(model->sourcePath().filename()));

          if (current.failed) {
            model->libraryOpenRequest.reset();
            model->relinkTicket = 0;
            model->notice = current.error;
          }

          if (model->libraryOpenRequest && current.resolveGeneration == model->libraryOpenRequest->ticket) {
            if (!current.resolveError.empty()) {
              model->notice = "Book not opened: " + current.resolveError;
            } else {
              model->resolvedLibraryOpen = std::move(*model->libraryOpenRequest);
              model->resolvedLibraryIdentity =
                current.resolvedBook
                  ? std::optional(ManagedBookPosition{current.catalogueIdentity, *current.resolvedBook})
                  : std::nullopt;
            }

            model->libraryOpenRequest.reset();
          }

          if (model->relinkTicket && current.relinkGeneration == model->relinkTicket) {
            model->relinkTicket = 0;
            model->notice =
              current.relinkError.empty() ? "File linked. Open to continue reading." : current.relinkError;

            if (current.relinkError.empty()) {
              try {
                model->retainRelinkedPosition(current.catalogueIdentity, current.relinkBookId, current.relinkOldPath,
                                              current.relinkNewPath);
                model->relocateRecent(current.relinkOldPath, current.relinkNewPath);
              } catch (const ReaderError &error) {
                model->notice = "File linked; recent history needs repair: " + std::string(error.what());
              }

              if (model->cardVisible && !model->cardOriginRemote && model->cardOriginLocal == current.relinkBookId) {
                model->closeCard();
                chrome->chooserFocusPending = true;
                chrome->chooserFolderFocus = false;
              }
            }
          }

          if (old->page != model->libraryState->page && !model->opdsVisible) {
            const auto &books = model->libraryState->page->books;
            const auto selected = std::ranges::find(books, selection, &LibraryBook::id);

            model->libraryIndex = selected == books.end() ? 0 : static_cast<std::size_t>(selected - books.begin());
          }

          if (model->libraryVisible && !model->opdsVisible)
            ReadingModel::require(app.tree().invalidate(chrome->libraryPane.node(), Invalidation::PAINT),
                                  "Could not repaint library results.");
        },
        SchedulerLane::DATA, SchedulerOverflow::REPLACE_LATEST),
      "Could not connect library delivery.");

    subscription_ = std::move(connection.subscription);
    service_->observe([publisher = std::move(connection.publisher)](std::shared_ptr<const LibraryState> state) {
      (void)publisher.publish(std::move(state));
    });
  }

  ~LibraryBinding() {
    service_->observe({});
    (void)scope_.close();
  }

private:
  std::shared_ptr<LibraryService> service_;
  UiScope scope_;
  Subscription subscription_;
};

class OpdsBinding {
public:
  OpdsBinding(Application &app, std::shared_ptr<ReadingModel> model, std::shared_ptr<ReaderChrome> chrome)
      : service_(model->opds) {
    scope_ = ReadingModel::require(app.scheduler().makeScope(), "Could not scope OPDS delivery.");
    auto connection = ReadingModel::require(
      app.scheduler().connect<OpdsState>(
        scope_,
        [model, chrome, &app](std::shared_ptr<const OpdsState> state) {
          const auto old = model->opdsState;
          model->opdsState = std::move(state);
          const auto &result = *model->opdsState;
          if (model->completeCatalogueSave(result)) {
            // A completion must not steal focus from a later navigation action.
            const auto focused = app.router().focused();
            if (model->libraryVisible && model->opdsVisible && !model->cardVisible && focused &&
                app.tree().contains(chrome->catalogueForm.node(), *focused).value_or(false))
              ReadingModel::require(chrome->libraryPane.focus(), "Could not focus saved catalogue.");
          }
          if (old->revision != model->opdsState->revision) {
            const auto &remote = *model->opdsState;
            model->libraryIndex = remote.rows.empty() ? 0 : std::min(remote.selectedRow, remote.rows.size() - 1);
            for (std::size_t i = 0; i < remote.rows.size(); ++i)
              if (remote.savedCatalogueId && remote.rows[i].catalogueId == remote.savedCatalogueId)
                model->libraryIndex = i;
          }
          if (model->opdsState->acquisition > model->opdsAcquisitionSeen) {
            model->opdsAcquisitionSeen = model->opdsState->acquisition;
            model->libraryQueryGeneration = model->library->requestQuery(model->libraryQuery);
            if (model->libraryVisible && model->opdsVisible)
              chrome->pendingOpen = model->opdsState->acquired;
          }
          if (model->libraryVisible && model->opdsVisible)
            ReadingModel::require(app.tree().invalidate(chrome->libraryPane.node(), Invalidation::PAINT),
                                  "Could not repaint OPDS results.");
        },
        SchedulerLane::DATA, SchedulerOverflow::REPLACE_LATEST),
      "Could not connect OPDS delivery.");
    subscription_ = std::move(connection.subscription);
    service_->observe([publisher = std::move(connection.publisher)](std::shared_ptr<const OpdsState> state) {
      (void)publisher.publish(std::move(state));
    });
  }

  ~OpdsBinding() {
    service_->observe({});
    (void)scope_.close();
  }

private:
  std::shared_ptr<OpdsService> service_;
  UiScope scope_;
  Subscription subscription_;
};

class BookCardBinding {
public:
  BookCardBinding(Application &app, std::shared_ptr<ReadingModel> model, std::shared_ptr<ReaderChrome> chrome)
      : service_(model->cards) {
    scope_ = ReadingModel::require(app.scheduler().makeScope(), "Could not scope book details.");
    auto connection = ReadingModel::require(
      app.scheduler().connect<BookCardState>(
        scope_,
        [model, chrome, &app](std::shared_ptr<const BookCardState> state) {
          if (model->cardVisible && state->generation == model->cardRequest) {
            model->cardState = std::move(state);
            model->cardDirty = true;
            ReadingModel::require(app.tree().invalidate(chrome->cardContainer.node(), Invalidation::LAYOUT),
                                  "Could not refresh book details.");
          }
        },
        SchedulerLane::DATA, SchedulerOverflow::REPLACE_LATEST),
      "Could not connect book details.");
    subscription_ = std::move(connection.subscription);
    service_->observe([publisher = std::move(connection.publisher)](std::shared_ptr<const BookCardState> state) {
      (void)publisher.publish(std::move(state));
    });
  }

  ~BookCardBinding() {
    service_->observe({});
    (void)scope_.close();
  }

private:
  std::shared_ptr<BookCardService> service_;
  UiScope scope_;
  Subscription subscription_;
};

/** @brief Build an all-files chooser, including tables and extensionless source names.
 * @param initialDirectory Book directory, or empty for the current directory.
 * @param homeDirectory Explicit native Home destination.
 * @return Owning options with no suffix filter; format admission remains with the loader.
 */
FileDialogOptions bookFileDialogOptions(std::filesystem::path initialDirectory, std::filesystem::path homeDirectory) {
  FileDialogOptions books;

  books.initialDirectory = initialDirectory.empty() ? std::filesystem::path(".") : std::move(initialDirectory);
  books.homeDirectory = std::move(homeDirectory);
  // An empty filter preserves the programme's all-files chooser policy.
  return books;
}

bool runReaderSession(const ReaderOptions &options, const std::shared_ptr<ReadingModel> &model, BackgroundPool &pool,
                      const std::shared_ptr<RasterContext> &resources, const std::shared_ptr<SourceBudget> &budget,
                      KeymapSelection &keymap) {
  if (!model->comic && model->currentText && !model->pendingReveal)
    model->pendingReveal = model->currentText;
  if (model->textFile && !model->pendingSourceSeek && model->currentSourceByte)
    model->pendingSourceSeek = model->currentSourceByte;
  model->searchMatch = {};
  model->pendingSearchJump = false;
  auto opened = openPortalsTerminal(options, *resources, budget, pool);

  if (!opened) {
    const auto &error = opened.error();

    if (reopenForGeometryChange(error)) {
      return true;
    }

    throw ReaderError(ErrorCode::IO_ERROR,
                      std::format("Could not open the native Portals graphics terminal (error {}, native {}, "
                                  "restoration {}, protocol {}).",
                                  static_cast<int>(error.kind), error.native_code, error.restoration_code,
                                  static_cast<int>(error.protocol_issue)));
  }

  auto native = std::move(*opened);
  model->terminalForeground.reset();
  model->terminalBackground.reset();

  if (native.defaultColors) {
    const auto &colors = *native.defaultColors;

    model->terminalForeground = RgbColor{colors.foreground.red, colors.foreground.green, colors.foreground.blue};
    model->terminalBackground = RgbColor{colors.background.red, colors.background.green, colors.background.blue};
  }

  model->palette = resolveReaderTheme(model->themeMode, model->terminalForeground, model->terminalBackground);

  auto &terminal = native.terminal;
  auto chrome = std::make_shared<ReaderChrome>(model);
  chrome->pane.csv = std::make_shared<CsvTableController>(budget, pool);
  auto search = std::make_shared<BookSearch>(model, chrome);

  ReaderPane pane = chrome->pane;
  pane.csv->statusLabel = pane.status;
  auto boundedSearch = std::make_shared<BoundedSearch>(model, chrome);
  ui::Ref<LineEdit> path;
  Application *application{};
  ManagedScene *themeScene{};
  ui::ActionSet actions;

  auto refresh = [&] {
    if (application) {
      if (auto result = application->tree().invalidate(pane.node(), Invalidation::PAINT); !result) {
        throw ReaderError(ErrorCode::IO_ERROR, "Could not invalidate Reader view.");
      }
    }
  };

  auto focusPane = [&] {
    chrome->closeSettings();
    ReadingModel::require(application->tree().setVisible(pane.csv->body.node(), static_cast<bool>(model->csv)),
                          "Could not activate the table viewport.");
    ReadingModel::require(application->tree().setVisible(pane.bounded.node(), static_cast<bool>(model->textFile)),
                          "Could not activate the bounded text viewport.");
    ReadingModel::require(
      application->tree().setVisible(pane.text.node(),
                                     !model->textFile && !model->csv && (!model->comic || !model->preference.images)),
      "Could not activate the text viewport.");
    ReadingModel::require(application->tree().setVisible(pane.image.node(), !model->textFile &&
                                                                              static_cast<bool>(model->comic) &&
                                                                              model->preference.images),
                          "Could not activate the page viewport.");
    chrome->read(*application);

    if (auto result = model->fullPageContents() ? chrome->contentsPane.focus() : pane.focus(); !result) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not focus reading pane.");
    }
  };

  auto attemptOpen = [&](const std::filesystem::path &submitted, std::optional<TextEncoding> encoding,
                         std::optional<DelimitedView> view = {}, std::optional<ManagedBookPosition> identity = {}) {
    try {
      model->open(submitted, encoding, view, std::move(identity));
      search->resetBook();
      boundedSearch->resetBook();
      focusPane();
    } catch (const TextEncodingError &error) {
      model->textEncodingCandidate = submitted;
      model->textEncodingSuggestion = error.suggestion;
      model->notice = error.what();
    } catch (const ReaderError &error) {
      model->notice = error.what();
    }

    refresh();
  };

  chrome->openResolvedBook = [&](LibraryOpenRequest request, std::optional<ManagedBookPosition> identity) {
    attemptOpen(request.path, request.encoding, request.view, std::move(identity));
  };
  auto requestOpen = [&](const std::filesystem::path &submitted, std::optional<TextEncoding> encoding = {},
                         std::optional<DelimitedView> view = {}) {
    model->resolvedLibraryOpen.reset();

    if (submitted.empty() || submitted == model->sourcePath()) {
      model->libraryOpenRequest.reset();
      attemptOpen(submitted, encoding, view);

      return;
    }

    if (model->libraryState->failed) {
      model->notice = model->libraryState->error;
      refresh();

      return;
    }

    model->libraryOpenRequest =
      LibraryOpenRequest{model->library->requestResolve(submitted), submitted, encoding, view};
    model->notice = "Resolving library identity...";
    model->library->start();
    refresh();
  };
  chrome->serviceFileMutation = [&] {
    const bool editingBusy = model->renameSubmit || model->pendingFileMutation || model->relocationTicket;

    ReadingModel::require(application->tree().setEnabled(chrome->renameName.node(), !editingBusy),
                          "Could not update the rename editor.");
    const auto fail = [&](std::string error) {
      model->notice = std::move(error);
      if (model->renameSelection) {
        model->renameError = model->notice;
      }
    };
    if (model->completedFileMutation) {
      auto done = std::move(*model->completedFileMutation);

      model->completedFileMutation.reset();
      const bool success = done.error.empty();
      bool resumed{};
      // A newer explicit open wins even before its source has completed worker resolution.
      if (chrome->pendingOpen || chrome->pendingEncodedOpen || chrome->pendingDelimitedView) {
        model->suspendedBook.reset();
      }
      try {
        if (!done.needsRecovery) {
          resumed = model->resumeMutatedBook(done.request, model->libraryState->catalogueIdentity, success);
        } else {
          model->suspendedBook.reset();
        }

        if (success) {
          model->relocateRecent(done.request.previous, done.request.destination);
        }
      } catch (const ReaderError &error) {
        done.error = "The file operation settled; saved state needs attention: " + std::string(error.what());
      }

      if (success) {
        model->notice = done.request.rename ? "Book renamed." : "Book moved.";
        if (!done.error.empty()) {
          model->notice += " " + done.error;
        }
        model->closeRename = done.request.rename;
        if (done.request.rename) {
          model->resumeRename = false;
        }
        model->renameSelection.reset();
        model->renameError.clear();
        if (model->cardVisible && !model->cardOriginRemote && model->cardOriginLocal == done.request.book.id) {
          model->closeCard();
        }
        if (resumed) {
          model->resumeReadingAfterMutation = true;
        } else {
          chrome->chooserFocusPending = true;
          chrome->chooserFolderFocus = false;
        }
      } else {
        fail(done.error);
      }
      model->fileMutationPrepared = false;
    }

    if (model->closeRename) {
      model->closeRename = false;
      if (chrome->renameDialog.opened().value_or(false)) {
        ReadingModel::require(chrome->renameDialog.dismiss().result(), "Could not close Rename.");
      }
    }
    if (model->resumeReadingAfterMutation && !chrome->chooserOpened()) {
      model->resumeReadingAfterMutation = false;
      search->resetBook();
      boundedSearch->resetBook();
      focusPane();
    }

    if (model->renameSubmit) {
      model->renameSubmit = false;
      if (model->renameSelection && !model->pendingFileMutation && !model->relocationTicket) {
        const auto name = textPath(model->renameDraft);
        const auto &old = model->renameSelection->previous;
        const auto lower = [](std::string value) {
          for (auto &ch : value) {
            if (ch >= 'A' && ch <= 'Z')
              ch += 'a' - 'A';
          }
          return value;
        };
        if (model->renameDraft.empty() || name.has_parent_path() || name.is_absolute() || name == "." || name == ".." ||
            model->renameDraft.find_first_of("/\\") != std::string::npos ||
            std::ranges::any_of(model->renameDraft, [](unsigned char ch) {
              return ch < 32 || ch == 127;
            })) {
          model->renameError = "Enter one filename, without folders or control characters.";
        } else if (lower(pathText(name.extension())) != lower(pathText(old.extension()))) {
          model->renameError = "Keep the original file extension: " + pathText(old.extension());
        } else {
          model->renameError.clear();
          model->pendingFileMutation =
            BookFileMutation{model->renameSelection->book, old, old.parent_path() / name, true};
        }
      }
    }

    if (model->pendingFileMutation && !model->relocationTicket) {
      try {
        if (model->libraryState->failed || !model->canMutateBookFiles()) {
          throw ReaderError(ErrorCode::IO_ERROR, "A saved, available library is required to move books.");
        }
        if (!model->fileMutationPrepared) {
          const bool suspended =
            model->suspendBookForMutation(*model->pendingFileMutation, model->libraryState->catalogueIdentity);
          model->fileMutationPrepared = true;
          if (suspended) {
            search->resetBook();
            boundedSearch->resetBook();
            model->notice = "Releasing the active book...";
            refresh();

            return;
          }
        }
        if (model->suspendedBook) {
          if (model->bookGeneration != model->suspendedBook->emptyGeneration) {
            model->suspendedBook.reset();
            throw ReaderError(ErrorCode::IO_ERROR, "File operation cancelled because the reading context changed.");
          }
          if (model->detachedSourceGeneration != model->suspendedBook->emptyGeneration) {
            return;
          }
        }
        model->inFlightFileMutation = *model->pendingFileMutation;
        const auto &request = *model->inFlightFileMutation;

        model->relocationTicket =
          model->library->requestRelocate(request.book.id, request.previous, request.destination);
        model->pendingFileMutation.reset();
        model->notice = request.rename ? "Renaming book..." : "Moving book...";
        model->library->start();
      } catch (const ReaderError &error) {
        auto request = std::exchange(model->pendingFileMutation, std::nullopt);

        model->inFlightFileMutation.reset();
        model->fileMutationPrepared = false;
        if (request) {
          try {
            model->resumeMutatedBook(*request, model->libraryState->catalogueIdentity, false);
          } catch (const ReaderError &) {
            model->suspendedBook.reset();
          }
        }
        fail(error.what());
      }
    }

    const bool busy = model->pendingFileMutation || model->relocationTicket;

    ReadingModel::require(application->tree().setEnabled(chrome->renameName.node(), !busy), "Could not update Rename.");
    if (chrome->renameDiagnostic.text().get().value_or("") != model->renameError) {
      ReadingModel::require(chrome->renameDiagnostic.text().set(model->renameError).result(),
                            "Could not show rename error.");
    }
  };

  auto openNativePath = [&](const std::filesystem::path &submitted) {
    requestOpen(submitted);
  };

  auto openPath = [&](std::string_view submitted) {
    try {
      openNativePath(textPath(submitted));
    } catch (const ReaderError &error) {
      model->notice = error.what();
      refresh();
    }
  };
  chrome->openBook = openNativePath;
  chrome->openEncodedBook = [&](const std::filesystem::path &submitted, TextEncoding encoding) {
    requestOpen(submitted, encoding);
  };
  chrome->changeDelimitedView = [&](DelimitedView view) {
    if (!model->isDelimited() && model->document->format != BookFormat::MARKDOWN)
      return;

    const auto path = model->sourcePath();
    const auto encoding = model->viewEncoding();

    requestOpen(path, encoding, view);
  };

  const auto commandCaption = [](std::string_view caption) {
    // The small English command catalog uses ASCII, so bytes equal cell columns.
    std::string padded(caption);

    padded.resize(std::max(padded.size(), COMMAND_CAPTION_COLUMNS), ' ');

    return padded;
  };

  auto open = actions.action(
    "open", ui::Action{{.caption = commandCaption("Open book"), .shortcut = "Ctrl+O"}, [&] {
                         model->relinkSelection.reset();
                         search->input(KeyEvent{.key = InputKey::ESCAPE});
                         boundedSearch->input(KeyEvent{.key = InputKey::ESCAPE});
                         chrome->read(*application);
                         chrome->layout(*application, terminal->size().value());
                         if (auto result = chrome->bookChooser.open(model->sourcePath().parent_path()); !result)
                           model->notice = "Could not start the book chooser. Retry Open.";
                       }});

  auto toggleCommands = [&] {
    chrome->toggle(*application);
    refresh();
  };

  auto commands = actions.action("commands", ui::Action{{.caption = "Menu", .shortcut = "F2"}, toggleCommands});
  auto read =
    actions.action("read", ui::Action{{.caption = commandCaption("Read book"), .shortcut = "F2"}, toggleCommands});
  auto settings =
    actions.action("settings", ui::Action{{.caption = commandCaption("Settings")}, [weak = std::weak_ptr(chrome)] {
                                            if (const auto owner = weak.lock())
                                              owner->settingsRequested = true;
                                          }});
  auto appearance =
    actions.action("appearance", ui::Action{{.caption = "Appearance..."}, [weak = std::weak_ptr(chrome)] {
                                              if (const auto owner = weak.lock()) {
                                                owner->closeSettings();
                                                owner->appearanceRequested = true;
                                              }
                                            }});
  auto contents = actions.action("contents", ui::Action{{.caption = commandCaption("Contents"), .shortcut = "F4"}, [&] {
                                                          chrome->showContents(*application);
                                                          refresh();
                                                        }});

  auto recent = actions.action("recent", ui::Action{{.caption = commandCaption("Recent books"), .shortcut = "F9"}, [&] {
                                                      if (model->recentAvailable()) {
                                                        try {
                                                          chrome->showRecent(*application);
                                                        } catch (const ReaderError &error) {
                                                          model->notice = error.what();
                                                        }
                                                        refresh();
                                                      }
                                                    }});

  auto align = actions.action("alignment", ui::Action{{.caption = commandCaption("Alignment"), .shortcut = "F5"}, [&] {
                                                        model->cycleAlignment();
                                                        focusPane();
                                                        refresh();
                                                      }});

  auto widthMode = actions.action(
    "width-mode", ui::Action{{.caption = commandCaption(model->widthModeCaption()), .shortcut = "Shift+F5"}, [&] {
                               model->cycleWidthMode();
                               refresh();
                             }});

  auto textEncoding = actions.action(
    "text-encoding",
    ui::Action{{.caption = commandCaption("Text encoding"), .shortcut = "Alt+E"}, [&] {
                 chrome->closeSettings();
                 if (model->textFile && !model->sourcePath().empty()) {
                   model->textEncodingCandidate = model->sourcePath();
                   const auto requested = model->textFile->requestedEncoding();
                   if (requested != TextEncoding::AUTO && requested != TextEncoding::STRICT_AUTO)
                     model->textEncodingSuggestion = requested;
                   else
                     model->textEncodingSuggestion.reset();
                 } else if ((model->csv || model->document->textDecoding) && !model->sourcePath().empty()) {
                   model->textEncodingCandidate = model->sourcePath();
                   model->textEncodingSuggestion =
                     model->csv ? model->csv->encoding : model->document->textDecoding->encoding;
                 }
               }});

  auto delimitedView = actions.action(
    "delimited-view",
    ui::Action{{.caption = commandCaption("View as text")}, [model, weak = std::weak_ptr(chrome)] {
                 if (const auto owner = weak.lock();
                     owner && (model->isDelimited() || model->document->format == BookFormat::MARKDOWN)) {
                   owner->closeSettings();
                   owner->pendingDelimitedView = model->textFile ? DelimitedView::TABLE : DelimitedView::TEXT;
                 }
               }});

  const auto bookmarkCommand = [model, &refresh](bool add) {
    try {
      model->requestNamedBookmarks(add);
    } catch (const ReaderError &error) {
      model->notice = "Bookmarks: " + std::string(error.what());
    }
    refresh();
  };
  auto addBookmark =
    actions.action("bookmark-add", ui::Action{{.caption = commandCaption("Add bookmark")}, [bookmarkCommand] {
                                                bookmarkCommand(true);
                                              }});
  auto bookmarkList =
    actions.action("bookmarks", ui::Action{{.caption = commandCaption("Bookmarks")}, [bookmarkCommand] {
                                             bookmarkCommand(false);
                                           }});

  auto documentInfo =
    actions.action("document-info", ui::Action{{.caption = commandCaption("Document info")}, [&] {
                                                 chrome->closeSettings();
                                                 chrome->showDocumentInfo(model->document->title, model->sourcePath());
                                               }});

  auto documentLinks = actions.action("document-links", ui::Action{{.caption = commandCaption("Link addresses")}, [&] {
                                                                     chrome->showDocumentLinks();
                                                                   }});

  auto images =
    actions.action("images", ui::Action{{.caption = commandCaption("Images on/off"), .shortcut = "F7"}, [&] {
                                          model->toggleImages();
                                          focusPane();
                                          refresh();
                                        }});

  auto theme = actions.action("theme", ui::Action{{.caption = commandCaption("Theme"), .shortcut = "F12"}, [&] {
                                                    const auto nextMode = nextThemeMode(model->themeMode);
                                                    const auto nextPalette = resolveReaderTheme(
                                                      nextMode, model->terminalForeground, model->terminalBackground);
                                                    auto sheet = readerStyleSheet(nextPalette);

                                                    ReadingModel::require(themeScene->theme(std::move(sheet)),
                                                                          "Could not change the Reader theme.");
                                                    // Dispatch completes the document revision before any new frame.
                                                    // A failed source update ends the session without publishing it.
                                                    model->themeMode = nextMode;
                                                    model->palette = nextPalette;
                                                    model->pendingThemeSave = true;
                                                    model->notice = "Theme: " + std::string(themeModeName(nextMode));
                                                    refresh();
                                                  }});

  auto link = [&](bool reverse) {
    model->selectLink = reverse;
    focusPane();
    refresh();
  };

  auto nextLink =
    actions.action("next-link", ui::Action{{.caption = commandCaption("Next link"), .shortcut = "F6"}, [&] {
                                             link(false);
                                           }});

  auto previousLink = actions.action(
    "previous-link", ui::Action{{.caption = commandCaption("Previous link"), .shortcut = "Shift+F6"}, [&] {
                                  link(true);
                                }});

  auto follow =
    actions.action("follow", ui::Action{{.caption = commandCaption("Follow link"), .shortcut = "Enter"}, [&] {
                                          model->activate();
                                          focusPane();
                                          refresh();
                                        }});

  auto back = actions.action("back", ui::Action{{.caption = commandCaption("Back"), .shortcut = "Alt+Left"}, [&] {
                                                  model->back();
                                                  focusPane();
                                                  refresh();
                                                }});

  auto move = [&](long long rows) {
    if (model->csv)
      (void)pane.csv->command(*application, rows < 0 ? "up" : "down");
    else if (model->textFile)
      (void)boundedMove(*model, pane.bounded, rows);
    else
      model->move(rows);
    focusPane();
    refresh();
  };

  auto up = actions.action("up", ui::Action{{.caption = commandCaption("Scroll up"), .shortcut = "Up / wheel"}, [&] {
                                              move(-1);
                                            }});

  auto down =
    actions.action("down", ui::Action{{.caption = commandCaption("Scroll down"), .shortcut = "Down / wheel"}, [&] {
                                        move(1);
                                      }});

  auto movePage = [&](int direction) {
    if (model->csv)
      (void)pane.csv->command(*application, direction < 0 ? "previous-page" : "next-page");
    else if (model->textFile)
      (void)boundedPage(*model, pane.bounded, direction);
    else
      model->pageBy(direction);
    focusPane();
    refresh();
  };

  auto previousPage =
    actions.action("previous-page", ui::Action{{.caption = commandCaption("Previous page"), .shortcut = "PgUp"}, [&] {
                                                 movePage(-1);
                                               }});

  auto nextPage =
    actions.action("next-page", ui::Action{{.caption = commandCaption("Next page"), .shortcut = "PgDn"}, [&] {
                                             movePage(1);
                                           }});

  auto beginning =
    actions.action("beginning", ui::Action{{.caption = commandCaption("Beginning"), .shortcut = "Home"}, [&] {
                                             if (model->csv)
                                               (void)pane.csv->command(*application, "beginning");
                                             else if (model->textFile)
                                               (void)boundedEdge(*model, pane.bounded, false);
                                             else
                                               model->edge(false);
                                             focusPane();
                                             refresh();
                                           }});

  auto ending = actions.action("ending", ui::Action{{.caption = commandCaption("End"), .shortcut = "End"}, [&] {
                                                      if (model->csv)
                                                        (void)pane.csv->command(*application, "ending");
                                                      else if (model->textFile)
                                                        (void)boundedEdge(*model, pane.bounded, true);
                                                      else
                                                        model->edge(true);
                                                      focusPane();
                                                      refresh();
                                                    }});

  auto fit =
    actions.action("page-fit", ui::Action{{.caption = commandCaption("Fit page/width"), .shortcut = "F8"}, [&] {
                                            model->fitComic();
                                            focusPane();
                                            refresh();
                                          }});

  auto zoomIn =
    actions.action("zoom-in", ui::Action{{.caption = commandCaption("Zoom in"), .shortcut = "Ctrl+Up"}, [&] {
                                           model->zoomComic(1);
                                           focusPane();
                                           refresh();
                                         }});

  auto zoomOut =
    actions.action("zoom-out", ui::Action{{.caption = commandCaption("Zoom out"), .shortcut = "Ctrl+Down"}, [&] {
                                            model->zoomComic(-1);
                                            focusPane();
                                            refresh();
                                          }});

  auto quit = actions.action("quit", ui::Action{{.caption = commandCaption("Quit"), .shortcut = "F10"}, [&] {
                                                  application->requestStop();
                                                }});

  auto library = actions.action("library", ui::Action{{.caption = commandCaption("Library")}, [&] {
                                                        if (!model->libraryVisible) {
                                                          search->input(KeyEvent{.key = InputKey::ESCAPE});
                                                          boundedSearch->input(KeyEvent{.key = InputKey::ESCAPE});
                                                        }
                                                        chrome->showLibrary(*application);
                                                        refresh();
                                                      }});
  const auto showOpds = [&] {
    model->closeCard();
    model->opdsVisible = true;
    model->libraryVisible = true;
    model->libraryIndex = 0;
    model->notice.clear();
    model->opds->home();
    model->opds->start();
    chrome->layout(*application, terminal->size().value());
    ReadingModel::require(chrome->libraryPane.focus(), "Could not focus OPDS results.");
    refresh();
  };
  auto opds = actions.action("opds", ui::Action{{.caption = "OPDS"}, showOpds});
  const auto showLocalBooks = [&](bool downloadsOnly) {
    model->closeCard();
    model->opdsVisible = false;
    model->libraryVisible = true;
    model->folderControls = false;
    model->notice.clear();

    if (model->libraryQuery.downloadedOnly != downloadsOnly) {
      model->libraryQuery.downloadedOnly = downloadsOnly;
      model->libraryQuery.includeMissing = true;
      model->libraryQuery.text.clear();
      model->libraryQuery.offset = 0;
      model->libraryIndex = 0;
      model->libraryFilterValid = true;
      ReadingModel::require(chrome->libraryFilter.text().set("").result(), "Could not reset library search.");
      chrome->libraryFilterChanged = false;
    }

    model->libraryQueryGeneration = model->library->requestQuery(model->libraryQuery);
    model->library->start();
    chrome->layout(*application, terminal->size().value());
    ReadingModel::require(chrome->libraryPane.focus(), "Could not focus local library.");
    refresh();
  };
  auto opdsLocal = actions.action("opds-local", ui::Action{{.caption = "Local books"}, [&] {
                                                             showLocalBooks(false);
                                                           }});
  auto downloads = actions.action("downloads", ui::Action{{.caption = "Downloads"}, [&] {
                                                            showLocalBooks(true);
                                                          }});
  auto downloadsRefresh =
    actions.action("downloads-refresh", ui::Action{{.caption = "Refresh"}, [&] {
                                                     model->notice.clear();
                                                     model->libraryQueryGeneration =
                                                       model->library->requestQuery(model->libraryQuery);
                                                     model->library->start();
                                                     refresh();
                                                   }});
  auto downloadsOpen = actions.action("downloads-open", ui::Action{{.caption = "Open"}, [&] {
                                                                     if (chrome->selectedLocalBook())
                                                                       chrome->activateLibrary();
                                                                     refresh();
                                                                   }});
  auto downloadsPath = actions.action(
    "downloads-path",
    ui::Action{{.caption = "Full path"}, [&] {
                 if (model->cardVisible && !model->cardOriginRemote && !model->cardSourcePath.empty()) {
                   chrome->showDocumentInfo(model->cardState->details.metadata.title, model->cardSourcePath);
                 } else if (const auto *book = chrome->selectedLocalBook(); book && !book->locations.empty()) {
                   const auto available = std::ranges::find_if(book->locations, &LibraryLocation::available);
                   const auto &path =
                     available == book->locations.end() ? book->locations.front().path : available->path;

                   chrome->showDocumentInfo(book->metadata.title, path);
                 }
                 refresh();
               }});
  auto findFile = actions.action(
    "find-file", ui::Action{{.caption = "Find file"}, [&] {
                              if (model->libraryState->failed) {
                                model->notice = model->libraryState->error;

                                return;
                              }

                              std::optional<LibraryBook> selected;

                              if (model->cardVisible && !model->cardOriginRemote) {
                                const auto &books = model->libraryState->page->books;
                                const auto found = std::ranges::find(books, model->cardOriginLocal, &LibraryBook::id);

                                if (found != books.end()) {
                                  selected = *found;
                                }
                              } else if (const auto *book = chrome->selectedLocalBook()) {
                                selected = *book;
                              }

                              if (!selected || selected->locations.empty()) {
                                return;
                              }

                              const auto previous = selected->locations.front().path;

                              model->relinkSelection = RelinkSelection{std::move(*selected), previous};
                              model->notice =
                                "Choose the same book at its new location; size and modification time must match.";
                              if (auto result = chrome->bookChooser.open(previous.parent_path()); !result) {
                                model->relinkSelection.reset();
                                model->notice = "Could not start Find file. Retry.";
                              }
                            }});
  const auto mutationSelection = [&]() -> std::optional<RelinkSelection> {
    if (!model->canMutateBookFiles() || model->libraryState->failed || model->libraryState->busy ||
        model->pendingFileMutation || model->relocationTicket || model->relinkTicket) {
      return {};
    }
    std::optional<LibraryBook> book;
    if (model->cardVisible && !model->cardOriginRemote) {
      const auto &books = model->libraryState->page->books;
      const auto found = std::ranges::find(books, model->cardOriginLocal, &LibraryBook::id);
      if (found != books.end())
        book = *found;
    } else if (const auto *selected = chrome->selectedLocalBook()) {
      book = *selected;
    }
    if (!book || book->locations.empty())
      return {};
    const auto previous = book->locations.front().path;

    return RelinkSelection{std::move(*book), previous};
  };
  auto renameBook = actions.action(
    "rename-book", ui::Action{{.caption = "Rename"}, [&] {
                                if (auto selected = mutationSelection()) {
                                  model->renameDraft = pathText(selected->previous.filename());
                                  model->renameSelection = std::move(selected);
                                  model->renameError.clear();
                                  ReadingModel::require(chrome->renameName.text().set(model->renameDraft).result(),
                                                        "Could not fill Rename.");
                                  ReadingModel::require(chrome->renameDialog.open().result(), "Could not open Rename.");
                                }
                              }});
  auto moveBook =
    actions.action("move-book", ui::Action{{.caption = "Move"}, [&] {
                                             if (auto selected = mutationSelection()) {
                                               const auto directory = selected->previous.parent_path();

                                               model->moveSelection = std::move(selected);
                                               if (auto result = chrome->folderChooser.open(directory); !result) {
                                                 model->moveSelection.reset();
                                                 model->notice = "Could not start the destination folder chooser.";
                                               }
                                             }
                                           }});
  auto renameApply = actions.action("rename-apply", ui::Action{{.caption = "Rename"}, [&] {
                                                                 model->renameDraft =
                                                                   chrome->renameName.text().get().value_or("");
                                                                 model->renameSubmit = true;
                                                                 refresh();
                                                               }});
  const auto connectOpds = [&](std::string text) {
    model->notice.clear();
    model->opds->connect(std::move(text));
    model->opds->start();
    ReadingModel::require(chrome->libraryPane.focus(), "Could not focus OPDS.");
    refresh();
  };
  const auto searchOpds = [&](std::string text) {
    model->notice.clear();
    model->opds->search(std::move(text));
    ReadingModel::require(chrome->libraryPane.focus(), "Could not focus OPDS.");
    refresh();
  };
  auto opdsConnect = actions.action("opds-connect", ui::Action{{.caption = "Connect"}, [&] {
                                                                 connectOpds(chrome->opdsUrl.text().get().value_or(""));
                                                               }});
  auto opdsSearch = actions.action("opds-search", ui::Action{{.caption = "Find"}, [&] {
                                                               searchOpds(chrome->opdsSearch.text().get().value_or(""));
                                                             }});
  auto opdsHome = actions.action("opds-home", ui::Action{{.caption = "Catalogues"}, [&] {
                                                           model->notice.clear();
                                                           model->opds->home();
                                                           ReadingModel::require(chrome->libraryPane.focus(),
                                                                                 "Could not focus OPDS results.");
                                                         }});
  const auto selectedCatalogue = [&]() -> const OpdsRow * {
    const auto &state = *model->opdsState;
    if (!state.manager || model->libraryIndex >= state.rows.size() ||
        !model->libraryFrame.acceptsSelection(model->bookGeneration, true, state.revision, state.busy,
                                              model->libraryState->page, model->libraryIndex))
      return nullptr;
    const auto &row = state.rows[model->libraryIndex];
    return row.kind == OpdsRow::Kind::CATALOGUE ? &row : nullptr;
  };
  const auto editCatalogue = [&](const OpdsRow *row) {
    model->catalogueEditor = true;
    model->catalogueSavePending = false;
    chrome->layout(*application, terminal->size().value());
    model->opdsEditingId = row ? row->catalogueId : 0;
    model->opdsNameDraft = row ? row->title : "";
    model->opdsUrlDraft = row ? row->url : "";
    ReadingModel::require(chrome->opdsName.text().set(model->opdsNameDraft).result(), "Could not set catalogue name.");
    ReadingModel::require(chrome->opdsUrl.text().set(model->opdsUrlDraft).result(), "Could not set catalogue URL.");
    ReadingModel::require(chrome->opdsName.focus(), "Could not focus catalogue name.");
  };
  const auto saveCatalogue = [&](std::string url) {
    model->notice.clear();
    if (const auto accepted = model->opds->saveCatalogue(chrome->opdsName.text().get().value_or(""), std::move(url),
                                                         model->opdsEditingId)) {
      model->catalogueSavePending = true;
      model->catalogueSaveTicket = *accepted;
    }
    ReadingModel::require(chrome->libraryPane.focus(), "Could not focus catalogues.");
    refresh();
  };
  auto opdsNew = actions.action("opds-new", ui::Action{{.caption = "New"}, [&] {
                                                         editCatalogue(nullptr);
                                                       }});
  auto opdsEdit = actions.action("opds-edit", ui::Action{{.caption = "Edit"}, [&] {
                                                           if (const auto row = selectedCatalogue())
                                                             editCatalogue(row);
                                                         }});
  auto opdsCloseEditor =
    actions.action("opds-close-editor", ui::Action{{.caption = "Cancel edit"}, [&] {
                                                     model->catalogueEditor = false;
                                                     model->catalogueSavePending = false;
                                                     chrome->layout(*application, terminal->size().value());
                                                     ReadingModel::require(chrome->libraryPane.focus(),
                                                                           "Could not return to catalogues.");
                                                     refresh();
                                                   }});
  auto opdsSave = actions.action("opds-save", ui::Action{{.caption = "Save"}, [&] {
                                                           saveCatalogue(chrome->opdsUrl.text().get().value_or(""));
                                                         }});
  auto opdsRemove = actions.action("opds-remove", ui::Action{{.caption = "Remove"}, [&] {
                                                               if (selectedCatalogue())
                                                                 model->opds->removeCatalogue(
                                                                   model->libraryIndex, model->opdsState->revision);
                                                             }});
  auto opdsOpen = actions.action("opds-open", ui::Action{{.caption = "Open"}, [&] {
                                                           if (selectedCatalogue())
                                                             chrome->activateLibrary();
                                                         }});
  auto opdsBack = actions.action("opds-back", ui::Action{{.caption = "Back"}, [&] {
                                                           model->notice.clear();
                                                           model->opds->back();
                                                           ReadingModel::require(chrome->libraryPane.focus(),
                                                                                 "Could not focus OPDS results.");
                                                         }});
  auto opdsNext = actions.action("opds-next", ui::Action{{.caption = "Next"}, [&] {
                                                           model->notice.clear();
                                                           model->opds->page(1);
                                                           ReadingModel::require(chrome->libraryPane.focus(),
                                                                                 "Could not focus OPDS results.");
                                                         }});
  auto opdsPrevious = actions.action(
    "opds-previous", ui::Action{{.caption = "Previous"}, [&] {
                                  model->notice.clear();
                                  model->opds->page(-1);
                                  ReadingModel::require(chrome->libraryPane.focus(), "Could not focus OPDS results.");
                                }});
  auto opdsCancel = actions.action("opds-cancel", ui::Action{{.caption = "Cancel"}, [&] {
                                                               model->opds->cancel();
                                                               ReadingModel::require(chrome->libraryPane.focus(),
                                                                                     "Could not focus OPDS results.");
                                                             }});
  auto opdsRetry = actions.action("opds-retry", ui::Action{{.caption = "Retry"}, [&] {
                                                             model->notice.clear();
                                                             model->opds->retry();
                                                             ReadingModel::require(chrome->libraryPane.focus(),
                                                                                   "Could not focus OPDS results.");
                                                           }});
  auto libraryFilter = actions.action(
    "library-filter",
    ui::Action{{.caption = "Search"}, [&] {
                 if (model->libraryVisible &&
                     (!model->opdsVisible || (!model->opdsState->busy && model->opdsState->canSearch)))
                   ReadingModel::require((model->opdsVisible ? chrome->opdsSearch : chrome->libraryFilter).focus(),
                                         "Could not focus library search.");
               }});
  const auto addLibraryRoot = [&](std::string_view text) {
    try {
      const auto root = model->selectedLibraryRoot && text == model->selectedLibraryRootDisplay
                          ? *model->selectedLibraryRoot
                          : textPath(text);
      model->library->addRoot(root);
      model->library->start();
      model->notice.clear();
      ReadingModel::require(chrome->libraryPane.focus(), "Could not focus the library.");
    } catch (const ReaderError &error) {
      model->notice = error.what();
    }
    refresh();
  };
  auto libraryFolders = actions.action(
    "library-folders", ui::Action{{.caption = "Folders"}, [&] {
                                    model->folderControls = !model->folderControls;
                                    chrome->layout(*application, terminal->size().value());
                                    ReadingModel::require(model->folderControls ? chrome->libraryRoot.focus()
                                                                                : chrome->libraryPane.focus(),
                                                          "Could not focus library folders.");
                                    refresh();
                                  }});
  auto libraryAdd =
    actions.action("library-add", ui::Action{{.caption = "Add folder"}, [&] {
                                               if (model->libraryVisible)
                                                 addLibraryRoot(chrome->libraryRoot.text().get().value_or(""));
                                             }});
  auto libraryBrowse = actions.action(
    "library-browse", ui::Action{{.caption = "Browse"}, [&] {
                                   std::filesystem::path start = model->sourcePath().parent_path();
                                   const auto draft = chrome->libraryRoot.text().get().value_or("");
                                   if (model->selectedLibraryRoot && draft == model->selectedLibraryRootDisplay) {
                                     start = *model->selectedLibraryRoot;
                                   } else if (!draft.empty()) {
                                     try {
                                       start = textPath(draft);
                                     } catch (const ReaderError &) {
                                       // An invalid draft does not prevent browsing from the current book.
                                     }
                                   }
                                   if (auto result = chrome->folderChooser.open(start); !result)
                                     model->notice = "Could not start the folder chooser. Retry Browse.";
                                 }});
  auto libraryRescan = actions.action("library-rescan", ui::Action{{.caption = "Rescan"}, [&] {
                                                                     if (model->libraryVisible)
                                                                       model->library->rescan();
                                                                   }});
  auto libraryCancel = actions.action("library-cancel", ui::Action{{.caption = "Cancel scan"}, [&] {
                                                                     if (model->libraryVisible) {
                                                                       model->library->cancel();
                                                                       model->notice =
                                                                         "Library scan cancellation requested.";
                                                                       refresh();
                                                                     }
                                                                   }});
  auto librarySort = actions.action("library-sort", ui::Action{{.caption = "Sort"}, [&] {
                                                                 if (!model->libraryVisible)
                                                                   return;
                                                                 switch (model->libraryQuery.sort) {
                                                                 case LibrarySort::TITLE:
                                                                   model->libraryQuery.sort = LibrarySort::AUTHOR;
                                                                   break;
                                                                 case LibrarySort::AUTHOR:
                                                                   model->libraryQuery.sort = LibrarySort::FORMAT;
                                                                   break;
                                                                 case LibrarySort::FORMAT:
                                                                   model->libraryQuery.sort = LibrarySort::RECENT;
                                                                   break;
                                                                 case LibrarySort::RECENT:
                                                                   model->libraryQuery.sort = LibrarySort::TITLE;
                                                                   break;
                                                                 }
                                                                 model->libraryQuery.offset = 0;
                                                                 chrome->queryLibrary();
                                                               }});
  auto libraryPrevious = actions.action("library-previous", ui::Action{{.caption = "Previous"}, [&] {
                                                                         if (model->libraryVisible)
                                                                           chrome->libraryPage(-1);
                                                                       }});
  auto libraryNext = actions.action("library-next", ui::Action{{.caption = "Next"}, [&] {
                                                                 if (model->libraryVisible)
                                                                   chrome->libraryPage(1);
                                                               }});

  chrome->showBookDetails = [&](bool pointer) {
    if (!model->libraryVisible || model->cardVisible)
      return;
    const auto &remote = *model->opdsState;
    const bool ready =
      pointer ? model->libraryFrame.accepts(model->bookGeneration, model->opdsVisible, remote.revision, remote.busy,
                                            model->libraryState->page)
              : model->libraryFrame.acceptsSelection(model->bookGeneration, model->opdsVisible, remote.revision,
                                                     remote.busy, model->libraryState->page, model->libraryIndex);
    if (!ready)
      return;
    auto initial = std::make_shared<BookCardState>();
    initial->busy = true;
    model->cardOriginIndex = model->libraryIndex;
    model->cardSourcePath.clear();
    if (model->opdsVisible) {
      if (remote.manager || model->libraryIndex >= remote.rows.size() || !remote.feed)
        return;
      const auto &row = remote.rows[model->libraryIndex];
      if (row.kind == OpdsRow::Kind::CATALOGUE || row.entry >= remote.feed->entries.size())
        return;
      const auto &entry = remote.feed->entries[row.entry];
      if (!std::ranges::any_of(entry.links, isOpdsAcquisition))
        return;
      initial->details.metadata = entry.metadata;
      initial->details.description = entry.description;
      model->cardRequest = model->cards->remote(entry, model->preference.images);
      model->cardOriginRemote = model->opdsState;
      model->cardOriginLocal = 0;
    } else {
      const auto &state = *model->libraryState;
      if (state.busy || state.queryGeneration != model->libraryQueryGeneration ||
          model->libraryIndex >= state.page->books.size())
        return;
      const auto &book = state.page->books[model->libraryIndex];
      initial->details.metadata = book.metadata;
      if (!book.locations.empty())
        model->cardSourcePath = book.locations.front().path;

      for (const auto &location : book.locations)
        if (location.available) {
          initial->local = location.path;
          model->cardSourcePath = location.path;
          break;
        }
      model->cardRequest = model->cards->local(book, model->preference.images);
      model->cardOriginLocal = book.id;
      model->cardOriginRemote.reset();
    }
    initial->generation = model->cardRequest;
    model->cardState = std::move(initial);
    model->preparedCard.reset();
    model->cardVisible = model->cardDirty = model->cardFocusPending = true;
    model->notice.clear();
    refresh();
  };
  auto bookDetails = actions.action("book-details", ui::Action{{.caption = "Details"}, [&] {
                                                                 chrome->showBookDetails(false);
                                                               }});
  auto cardBack = actions.action("book-card-back", ui::Action{{.caption = "Back to list"}, [&] {
                                                                if (model->cardVisible)
                                                                  chrome->closeBookDetails(*application);
                                                                refresh();
                                                              }});
  auto cardOpen = actions.action(
    "book-card-open", ui::Action{{.caption = "Open book"}, [&] {
                                   if (!model->cardVisible || model->preparedCard != model->cardState ||
                                       model->cardState->generation != model->cardRequest)
                                     return;
                                   if (model->cardOriginRemote) {
                                     const auto origin = model->cardOriginRemote;
                                     const auto row = model->cardOriginIndex;
                                     if (model->opdsState->revision != origin->revision || model->opdsState->busy)
                                       return;
                                     chrome->closeBookDetails(*application);
                                     model->opds->activate(row, origin->revision);
                                   } else if (!model->cardState->local.empty()) {
                                     const auto path = model->cardState->local;
                                     model->closeCard();
                                     chrome->pendingOpen = path;
                                   }
                                   refresh();
                                 }});

  auto find = actions.action(
    "find",
    ui::Action{{.caption = commandCaption("Find text"), .shortcut = "Ctrl+F"}, [&] {
                 if (model->libraryVisible) {
                   if (model->cardVisible)
                     return;
                   if (!model->opdsVisible || (!model->opdsState->busy && model->opdsState->canSearch))
                     ReadingModel::require((model->opdsVisible ? chrome->opdsSearch : chrome->libraryFilter).focus(),
                                           "Could not focus library search.");
                 } else {
                   model->pathEditor = false;
                   chrome->layout(*application, terminal->size().value());
                   if (model->textFile)
                     boundedSearch->show();
                   else
                     search->show();
                 }
               }});

  auto findNext = actions.action("find-next", ui::Action{{.caption = commandCaption("Next match"), .shortcut = "F3"},
                                                         [search, boundedSearch, model] {
                                                           if (model->textFile)
                                                             boundedSearch->navigate(false);
                                                           else
                                                             search->navigate(false);
                                                         }});

  auto findPrevious =
    actions.action("find-previous", ui::Action{{.caption = commandCaption("Previous match"), .shortcut = "Shift+F3"},
                                               [search, boundedSearch, model] {
                                                 if (model->textFile)
                                                   boundedSearch->navigate(true);
                                                 else
                                                   search->navigate(true);
                                               }});

  std::function<void()> updateKeyLabels;
  auto reloadKeys = actions.action("reload-keymap", ui::Action{{.caption = commandCaption("Reload keys")}, [&] {
                                                                 keymap.reload(*model);
                                                                 updateKeyLabels();
                                                                 refresh();
                                                               }});
  const std::vector<std::pair<std::string_view, ui::ActionRef>> keyActions{{"commands", commands},
                                                                           {"read", read},
                                                                           {"open", open},
                                                                           {"library", library},
                                                                           {"opds", opds},
                                                                           {"opds-local", opdsLocal},
                                                                           {"opds-connect", opdsConnect},
                                                                           {"opds-search", opdsSearch},
                                                                           {"opds-home", opdsHome},
                                                                           {"opds-back", opdsBack},
                                                                           {"opds-next", opdsNext},
                                                                           {"opds-previous", opdsPrevious},
                                                                           {"opds-cancel", opdsCancel},
                                                                           {"opds-retry", opdsRetry},
                                                                           {"opds-new", opdsNew},
                                                                           {"opds-edit", opdsEdit},
                                                                           {"opds-save", opdsSave},
                                                                           {"opds-remove", opdsRemove},
                                                                           {"opds-open", opdsOpen},
                                                                           {"library-filter", libraryFilter},
                                                                           {"book-details", bookDetails},
                                                                           {"find-file", findFile},
                                                                           {"rename-book", renameBook},
                                                                           {"move-book", moveBook},
                                                                           {"book-card-back", cardBack},
                                                                           {"book-card-open", cardOpen},
                                                                           {"library-add", libraryAdd},
                                                                           {"library-folders", libraryFolders},
                                                                           {"opds-close-editor", opdsCloseEditor},
                                                                           {"library-rescan", libraryRescan},
                                                                           {"library-cancel", libraryCancel},
                                                                           {"library-sort", librarySort},
                                                                           {"library-next", libraryNext},
                                                                           {"library-previous", libraryPrevious},
                                                                           {"recent", recent},
                                                                           {"contents", contents},
                                                                           {"bookmark-add", addBookmark},
                                                                           {"bookmarks", bookmarkList},
                                                                           {"alignment", align},
                                                                           {"width-mode", widthMode},
                                                                           {"images", images},
                                                                           {"theme", theme},
                                                                           {"text-encoding", textEncoding},
                                                                           {"delimited-view", delimitedView},
                                                                           {"next-link", nextLink},
                                                                           {"previous-link", previousLink},
                                                                           {"follow", follow},
                                                                           {"back", back},
                                                                           {"up", up},
                                                                           {"down", down},
                                                                           {"previous-page", previousPage},
                                                                           {"next-page", nextPage},
                                                                           {"beginning", beginning},
                                                                           {"ending", ending},
                                                                           {"page-fit", fit},
                                                                           {"zoom-in", zoomIn},
                                                                           {"zoom-out", zoomOut},
                                                                           {"quit", quit},
                                                                           {"find", find},
                                                                           {"find-next", findNext},
                                                                           {"find-previous", findPrevious},
                                                                           {"reload-keymap", reloadKeys}};

  updateKeyLabels = [&] {
    model->libraryHint = keymap.keys.label("library", KeymapContext::LIST);
    model->commandsHint = keymap.keys.label("commands", KeymapContext::LIST);
    model->followHint = keymap.keys.label("follow", KeymapContext::LIST);
    model->detailsHint = keymap.keys.label("book-details", KeymapContext::LIST);

    for (const auto &[id, action] : keyActions) {
      auto metadata = ReadingModel::require(action.snapshot(), "Could not read Reader key labels.");
      auto updated = *metadata;

      updated.shortcut = keymap.keys.label(id);

      if (id == "commands") {
        updated.caption = updated.shortcut.empty() ? "Menu" : "Menu (" + updated.shortcut + ")";
      }

      ReadingModel::require(action.set(std::move(updated)).result(), "Could not update Reader key labels.");
    }
  };

  auto selectKeymap = [&](KeymapProfile selected) {
    keymap.select(selected, *model);
    updateKeyLabels();
    refresh();
  };

  const auto invokeCommand = [&](std::string_view id) {
    if (model->csv && pane.csv->command(*application, id)) {
      refresh();
      return;
    }

    if (id == "scroll-page") {
      if (model->textFile)
        (void)boundedPage(*model, pane.bounded, 1);
      else
        model->scrollPage();
      refresh();

      return;
    }

    for (const auto &[command, action] : keyActions) {
      if (command == id) {
        ReadingModel::require(action.invoke().result(), "Could not invoke Reader command.");

        return;
      }
    }
  };

  chrome->menuActions = {read,         settings,      open,         library,      downloads,    recent,
                         contents,     addBookmark,   bookmarkList, find,         findNext,     findPrevious,
                         align,        widthMode,     images,       theme,        textEncoding, delimitedView,
                         documentInfo, documentLinks, nextLink,     previousLink, follow,       back,
                         up,           down,          previousPage, nextPage,     beginning,    ending,
                         fit,          zoomIn,        zoomOut,      reloadKeys,   quit};

  updateKeyLabels();

  auto synchronizeCommands = [&] {
    const auto update = [](const ui::ActionRef &action, bool visible, bool enabled = true) {
      const auto snapshot = action.snapshot();

      if (!snapshot) {
        throw ReaderError(ErrorCode::IO_ERROR, "Could not read Reader command state.");
      }

      if ((*snapshot)->visible == visible && (*snapshot)->enabled == enabled) {
        return;
      }

      auto metadata = **snapshot;

      metadata.visible = visible;
      metadata.enabled = enabled;

      if (!action.set(std::move(metadata)).result()) {
        throw ReaderError(ErrorCode::IO_ERROR, "Could not update Reader commands.");
      }
    };

    const auto setCaption = [](const ui::ActionRef &action, std::string caption) {
      const auto snapshot = ReadingModel::require(action.snapshot(), "Could not inspect action caption.");

      if (snapshot->caption == caption)
        return;

      auto metadata = *snapshot;

      metadata.caption = std::move(caption);
      ReadingModel::require(action.set(std::move(metadata)).result(), "Could not update action caption.");
    };
    const bool compactDownloads = model->libraryVisible && !model->opdsVisible && model->libraryQuery.downloadedOnly &&
                                  terminal->size().value().width < 40;

    setCaption(opdsLocal, compactDownloads ? "Library" : "Local books");
    setCaption(downloadsPath, compactDownloads ? "Path" : "Full path");
    setCaption(cardBack, compactDownloads ? "Back" : "Back to list");

    const bool comic = static_cast<bool>(model->comic);
    update(textEncoding, model->csv || model->document->textDecoding.has_value() || model->textFile.has_value(),
           !model->sourcePath().empty());
    update(addBookmark, !model->libraryVisible && !model->sourcePath().empty(), model->canNamedBookmarks(true));
    update(bookmarkList, !model->libraryVisible && !model->sourcePath().empty(), model->canNamedBookmarks());
    update(documentInfo, !model->libraryVisible && !model->sourcePath().empty());
    update(documentLinks, !model->libraryVisible && model->sdk && model->sdk->linkCount() != 0);
    update(delimitedView, model->isDelimited() || model->document->format == BookFormat::MARKDOWN);

    auto viewMetadata = ReadingModel::require(delimitedView.snapshot(), "Could not inspect the table view command.");
    auto viewCaption =
      commandCaption(model->document->format == BookFormat::MARKDOWN ? model->textFile ? "Read Markdown" : "View source"
                     : model->csv                                    ? "View as text"
                                                                     : "View as table");

    if (viewMetadata->caption != viewCaption) {
      auto updated = *viewMetadata;

      updated.caption = std::move(viewCaption);
      ReadingModel::require(delimitedView.set(std::move(updated)).result(), "Could not update the table view command.");
    }

    for (const auto &action : {libraryAdd, libraryRescan, libraryCancel, librarySort, libraryNext, libraryPrevious})
      update(action, model->libraryVisible && !model->cardVisible && !model->opdsVisible);
    const auto &remote = *model->opdsState;
    const bool remoteVisible = model->libraryVisible && !model->cardVisible && model->opdsVisible;
    const bool manager = remoteVisible && remote.manager;
    const bool browsing = remoteVisible && !remote.manager;
    const bool downloadedList = model->libraryVisible && !model->opdsVisible && model->libraryQuery.downloadedOnly;
    update(downloads, !downloadedList);
    update(opdsLocal, remoteVisible || (downloadedList && !model->cardVisible));
    update(downloadsRefresh, downloadedList && !model->cardVisible, !model->libraryState->busy);
    const bool downloadedReady = downloadedList && !model->cardVisible && !model->libraryState->busy &&
                                 model->libraryState->queryGeneration == model->libraryQueryGeneration &&
                                 model->libraryIndex < model->libraryState->page->books.size();
    update(downloadsOpen, downloadedList && !model->cardVisible, downloadedReady);
    update(downloadsPath, downloadedList, model->cardVisible ? !model->cardSourcePath.empty() : downloadedReady);
    const bool localSelectionReady = !model->libraryState->busy && model->libraryFilterValid &&
                                     model->libraryState->queryGeneration == model->libraryQueryGeneration &&
                                     model->libraryIndex < model->libraryState->page->books.size();
    // Availability precedes painting. The activation handler separately validates the painted selection.
    update(findFile, model->libraryVisible && !model->opdsVisible,
           !model->libraryState->busy && !model->libraryState->failed && !model->relinkTicket &&
             (model->cardVisible ? !model->cardOriginRemote && !model->cardSourcePath.empty() : localSelectionReady));
    const bool mutationReady = model->canMutateBookFiles() && !model->libraryState->failed && localSelectionReady &&
                               !model->pendingFileMutation && !model->relocationTicket && !model->relinkTicket;
    const bool mutationVisible = model->libraryVisible && !model->opdsVisible;
    const bool mutationCard = model->cardVisible && !model->cardOriginRemote && !model->cardSourcePath.empty();

    update(renameBook, mutationVisible,
           mutationReady || (mutationCard && model->canMutateBookFiles() && !model->pendingFileMutation &&
                             !model->relocationTicket && !model->libraryState->failed));
    update(moveBook, mutationVisible,
           mutationReady || (mutationCard && model->canMutateBookFiles() && !model->pendingFileMutation &&
                             !model->relocationTicket && !model->libraryState->failed));
    update(renameApply, true, !model->pendingFileMutation && !model->relocationTicket);
    update(opdsNew, manager, !remote.busy);
    for (const auto &action : {opdsSave, opdsConnect, opdsCloseEditor})
      update(action, manager && model->catalogueEditor, !remote.busy);
    for (const auto &action : {opdsOpen, opdsEdit, opdsRemove})
      update(action, manager && !remote.rows.empty(), !remote.busy);
    update(opdsHome, browsing);
    update(opdsBack, browsing, !remote.busy && remote.canBack);
    update(opdsNext, browsing && remote.canNext, !remote.busy);
    update(opdsPrevious, browsing && remote.canPrevious, !remote.busy);
    update(opdsSearch, browsing, !remote.busy && remote.canSearch);
    update(opdsCancel, remoteVisible && remote.busy);
    update(opdsRetry, remoteVisible && remote.canRetry, !remote.busy);
    update(libraryFolders,
           model->libraryVisible && !model->cardVisible && !model->opdsVisible && !model->libraryQuery.downloadedOnly);
    update(libraryCancel, model->libraryVisible && !model->opdsVisible && model->libraryState->scanning);
    update(libraryPrevious, model->libraryVisible && !model->opdsVisible && model->libraryQuery.offset != 0);
    update(libraryNext, model->libraryVisible && !model->opdsVisible &&
                          model->libraryQuery.offset + model->libraryQuery.limit < model->libraryState->page->total);
    update(libraryFilter, model->libraryVisible && !model->cardVisible,
           !model->opdsVisible || (!remote.busy && remote.canSearch));
    update(bookDetails, model->libraryVisible && !model->cardVisible && model->bookDetailsAvailable());
    update(cardBack, model->cardVisible);
    update(cardOpen, model->cardVisible, model->cardOriginRemote || !model->cardState->local.empty());
    auto cardMetadata = ReadingModel::require(cardOpen.snapshot(), "Could not inspect book details action.");
    std::string cardCaption = model->cardOriginRemote ? "Choose format" : compactDownloads ? "Open" : "Open book";
    if (model->cardOriginRemote && model->cardOriginIndex < model->cardOriginRemote->rows.size()) {
      const auto &row = model->cardOriginRemote->rows[model->cardOriginIndex];
      if (row.kind == OpdsRow::Kind::DOWNLOAD)
        cardCaption = row.title;
    }
    if (cardMetadata->caption != cardCaption) {
      auto changed = *cardMetadata;
      changed.caption = cardCaption;
      ReadingModel::require(cardOpen.set(std::move(changed)).result(), "Could not update book details action.");
    }

    update(recent, model->recentAvailable());
    update(contents, model->contentsCount() != 0);
    update(align, model->hasText && !model->textFile);
    update(widthMode, model->widthModeAvailable());

    const auto widthMetadata = ReadingModel::require(widthMode.snapshot(), "Could not inspect the width command.");
    const auto widthCaption = commandCaption(model->widthModeCaption());

    if (widthMetadata->caption != widthCaption) {
      auto changed = *widthMetadata;

      changed.caption = widthCaption;
      ReadingModel::require(widthMode.set(std::move(changed)).result(), "Could not update the width command.");
    }

    update(images, model->hasIllustrations);
    update(nextLink, model->hasInternalLinks);
    update(previousLink, model->hasInternalLinks);
    update(follow, model->hasInternalLinks || model->contents, !model->selectedLink.empty() || model->contents);
    update(back, true, !model->history.empty() || model->fullPageContents());
    update(fit, comic);
    update(zoomIn, comic);
    update(zoomOut, comic);
    update(find, model->hasText);
    if (model->cardVisible)
      update(find, false);
    update(findNext, model->hasText);
    update(findPrevious, model->hasText);
    if (model->libraryVisible) {
      for (const auto &action :
           {align, images, nextLink, previousLink, follow, back, fit, zoomIn, zoomOut, findNext, findPrevious})
        update(action, false);
    }
  };

  auto chooseEncoding = [model, weak = std::weak_ptr(chrome)](TextEncoding encoding) {
    auto owner = weak.lock();

    if (!owner || !model->textEncodingCandidate)
      return;

    // Own the exact candidate before dismissal invokes its cancellation observer.
    ReaderChrome::EncodedOpen request{*model->textEncodingCandidate, encoding};
    bool unchanged = false;

    if (request.path == model->sourcePath()) {
      if (model->csv)
        unchanged = model->csv->encoding == encoding;
      else if (model->textFile)
        unchanged = model->textFile->requestedEncoding() == encoding;
      else if (model->document->textDecoding)
        unchanged = model->document->textDecoding->encoding == encoding;
    }

    auto dismissed = owner->textEncodingChooser.dismiss().result();
    const auto stillOpen = owner->textEncodingChooser.opened();

    if (stillOpen && !*stillOpen) {
      if (!unchanged)
        owner->pendingEncodedOpen = std::move(request);
    } else if (!dismissed) {
      model->notice = "Could not close the encoding chooser. Retry or cancel.";
    }
  };

  std::vector<ui::ActionRef> encodingActions;
  chrome->encodingPreferred = actions.action(
    "encoding-preferred", ui::Action{{.caption = "Suggested"}, [model, chooseEncoding] {
                                       chooseEncoding(model->textEncodingSuggestion.value_or(TextEncoding::UTF8));
                                     }});
  for (const auto &info : textEncodings()) {
    encodingActions.push_back(
      actions.action(std::string("encoding-") + std::string(info.name),
                     ui::Action{{.caption = std::string(info.label)}, [chooseEncoding, encoding = info.encoding] {
                                  chooseEncoding(encoding);
                                }}));
  }

  const auto themeChoice = [model](ThemeMode mode, std::string_view label) {
    const auto palette = resolveReaderTheme(mode, model->terminalForeground, model->terminalBackground);

    return ui::ThemeChoice(
      themeModeName(mode), label,
      [palette] {
        return readerStyleSheet(palette);
      },
      TextValue{"Preview dialog colors. Apply updates the book."});
  };

  ui::ThemeSelectorOptions appearanceOptions;

  appearanceOptions.title = TextValue{"Appearance"};
  appearanceOptions.openingShortcut = std::nullopt;
  appearanceOptions.onCommitted = [model](std::string_view id) -> std::expected<void, ManagedError> {
    // The catalog owns the ID; this callback consumes the borrow synchronously.
    // Dispatch updates document presentation before the next rendered frame.
    const auto mode = parseThemeMode(id).value();

    model->themeMode = mode;
    model->palette = resolveReaderTheme(mode, model->terminalForeground, model->terminalBackground);
    model->pendingThemeSave = true;
    model->notice = "Theme: " + std::string(themeModeName(mode));

    return {};
  };

  ui::SceneOptions sceneOptions;
  ui::ControlSettings dialogAppearance;

  dialogAppearance.dialog.titlePlacement = DialogTitlePlacement::FRAME;
  dialogAppearance.dialog.frame.pattern = FramePattern::ROUNDED;
  dialogAppearance.dialog.frame.titleDecoration = TitleDecoration::SQUARE;

  for (const auto *type : {"Dialog", "ThemeSelector"})
    sceneOptions.controls.defaults(type, dialogAppearance);

  auto scene = ui::scene(
    [&](ManagedScene &managedScene, Application &app) {
      application = &app;
      search->attach(managedScene, app);
      pane.csv->attach(app);
      boundedSearch->attach(managedScene, app);

      // clang-format off
    auto body = ui::vbox(
      ui::hbox(ui::label(chrome->bookHeading, "Reader").flexX(1),
               ui::button(commands).fitWidth()),
      ui::hbox(chrome->pathEntry, ui::label("Path ").fitWidth(), ui::lineEdit(path, model->pathDraft).flexX(1),
               ui::button("Cancel", [&] { model->notice.clear(); focusPane(); })).visible(false),
      ui::findBar(search->bar, search->source(), BookSearchProjection{}, "", search->configuration()).visible(false),
      ui::findBar(boundedSearch->bar, pane.bounded, "", boundedSearch->configuration()).visible(false),
      ui::vbox(chrome->libraryContainer,
        ui::vbox(chrome->localLibraryControls,
        ui::hbox(ui::label("Search ").fitWidth(), ui::lineEdit(chrome->libraryFilter, model->libraryQuery.text).flexX(1),
                 ui::button(libraryFilter).fitWidth(), ui::button(librarySort).fitWidth()),
        ui::hbox(chrome->localFolderActions, ui::button(opds), ui::button(bookDetails), ui::button(libraryFolders), ui::button(libraryCancel)),
        ui::vbox(chrome->downloadControls,
          ui::hbox(ui::button(opdsLocal), ui::button(opds), ui::button(downloadsRefresh)),
          ui::hbox(ui::button(downloadsOpen), ui::button(bookDetails), ui::button(downloadsPath))
        ).visible(false),
        ui::hbox(ui::button(findFile), ui::button(renameBook), ui::button(moveBook)),
        ui::hbox(ui::button(libraryPrevious), ui::button(libraryNext), ui::button(downloads)),
        ui::vbox(chrome->folderPanel,
          ui::hbox(ui::label("Folder ").fitWidth(), ui::lineEdit(chrome->libraryRoot, model->libraryRootDraft).flexX(1),
                   ui::button(libraryBrowse).fitWidth(),
                   ui::button(libraryAdd).fitWidth()),
          ui::hbox(ui::button(libraryRescan))
        ).visible(false)),
        ui::vbox(chrome->opdsControls,
          ui::vbox(chrome->opdsManagerControls,
            ui::hbox(ui::button(chrome->catalogueOpenButton, opdsOpen), ui::button(chrome->catalogueNewButton, opdsNew), ui::button(chrome->catalogueEditButton, opdsEdit), ui::button(chrome->catalogueRemoveButton, opdsRemove), ui::button(chrome->catalogueLocalButton, opdsLocal), ui::button(chrome->catalogueCancelButton, opdsCancel)),
            ui::vbox(chrome->catalogueForm,
              ui::hbox(ui::label("Name ").fitWidth(), ui::lineEdit(chrome->opdsName, model->opdsNameDraft).flexX(1)),
              ui::hbox(ui::label("URL  ").fitWidth(), ui::lineEdit(chrome->opdsUrl, model->opdsUrlDraft).flexX(1)),
              ui::hbox(ui::button(chrome->catalogueSaveButton, opdsSave), ui::button(chrome->catalogueConnectButton, opdsConnect), ui::button(chrome->catalogueCloseButton, opdsCloseEditor))
            ).visible(false)
          ),
          ui::vbox(chrome->opdsBrowseControls,
            ui::hbox(ui::button(chrome->opdsHomeButton, opdsHome), ui::button(chrome->opdsBackButton, opdsBack), ui::button(chrome->opdsLocalButton, opdsLocal)),
            ui::hbox(ui::button(chrome->opdsPreviousButton, opdsPrevious), ui::button(chrome->opdsNextButton, opdsNext), ui::button(chrome->opdsDetailsButton, bookDetails), ui::button(chrome->opdsCancelButton, opdsCancel)),
            ui::hbox(ui::label("Search books ").fitWidth(), ui::lineEdit(chrome->opdsSearch, model->opdsSearchDraft).flexX(1), ui::button(chrome->opdsFindButton, opdsSearch))
          ).visible(false),
          ui::vbox(chrome->opdsErrorPanel,
            ui::spacing(1),
            ui::border(ui::vbox(
              ui::label("Catalogue request failed").classes("reader-opds-error-surface reader-opds-error-title").flexX(1),
              ui::custom<OpdsMessage>(chrome->opdsErrorMessage, model).classes("reader-opds-error-surface").flexX(1),
              ui::hbox(
                ui::button(chrome->opdsRetryButton, opdsRetry).classes("reader-opds-error-surface").fitWidth(),
                ui::label("").classes("reader-opds-error-surface").flexX(1)
              ).flexX(1)
            )).classes("reader-opds-error-surface reader-opds-error-frame").flexX(1),
            ui::spacing(1)
          ).visible(false)
        ).visible(false),
        ui::custom<ContentsPane>(chrome->libraryPane, model, false, true)
          .onEvent([&](ContentsPane &view, const RoutedEvent &event) -> std::expected<EventReply, TreeError> {
            const auto result = view.event(event);

            if (result == ContentsInput::IGNORED) return EventReply::IGNORED;

            model->notice.clear();
            ReadingModel::require(application->tree().invalidate(chrome->libraryPane.node(), Invalidation::PAINT),
                                  "Could not repaint library selection.");
            if (result == ContentsInput::OPEN_LIBRARY) chrome->activateLibrary();
            if (result == ContentsInput::BOOK_DETAILS) chrome->showBookDetails(true);
            if (result == ContentsInput::RETURN_TO_BOOK) chrome->returnToBook = true;
            refresh();

            return EventReply::HANDLED;
          }).flexX(1).flexY(1).framed("rounded", "Library"),
        ui::label(chrome->libraryStatus, "Library loading...").classes("reader-status").height(1).flexX(1)
      ).flexX(1).flexY(1).visible(false),
      ui::vbox(chrome->cardContainer,
        ui::hbox(ui::button(cardBack), ui::button(cardOpen), ui::button(downloadsPath)),
        ui::hbox(ui::button(findFile), ui::button(renameBook), ui::button(moveBook)),
        ui::spacing(1),
        ui::label("")
          .framed(FrameOptions{.sides = {.top = true, .right = false, .bottom = false, .left = false}})
          .height(1).flexX(1),
        ui::spacing(1),
        ui::hbox(
          ui::mixedDocument(chrome->cardText, model->cardTextSdk->source(), model->cardTextSdk->revision(), DOCUMENT_VIEW)
            .maxWidth(BOOK_CARD_MAX_TEXT_COLUMNS).flexX(1).flexY(1),
          ui::mixedDocument(chrome->cardCover, model->cardCoverSdk->source(), model->cardCoverSdk->revision(), DOCUMENT_VIEW)
            .flexY(1).visible(false)
        ).flexX(1).flexY(1),
        ui::label(chrome->cardStatus, "Loading book details...").classes("reader-status").height(1)
      ).flexX(1).flexY(1).visible(false),
      ui::hbox(chrome->mainBody,
        ui::vbox(chrome->commandContainer,
          ui::scrollArea(chrome->commandScroll,
            ui::menu(chrome->menu, chrome->menuActions).flexX(1),
            {.horizontal = ScrollBarPolicy::NEVER, .vertical = ScrollBarPolicy::AUTO, .focusable = false})
            .flexX(1).flexY(1).framed("rounded", "Menu / Tab focus"))
          .flexX(1).flexY(1),
        ui::custom<ContentsPane>(chrome->contentsPane, model)
          .onEvent([&](ContentsPane &view, const RoutedEvent &event) -> std::expected<EventReply, TreeError> {
            const auto result = view.event(event);

            if (result == ContentsInput::IGNORED) {
              return EventReply::IGNORED;
            }

            if (result == ContentsInput::RETURN_TO_BOOK) {
              chrome->returnToBook = true;
            }

            model->notice.clear();

            if (auto changed = application->tree().invalidate(chrome->contentsPane.node(), Invalidation::PAINT); !changed) {
              return std::unexpected(changed.error());
            }

            refresh();

            return EventReply::HANDLED;
          }).flexX(1).flexY(1).framed(chrome->contentsFrame, "rounded", "Contents").visible(false),
        ui::custom<ContentsPane>(chrome->recentPane, model, true)
          .onEvent([&](ContentsPane &view, const RoutedEvent &event) -> std::expected<EventReply, TreeError> {
            const auto result = view.event(event);

            if (result == ContentsInput::IGNORED) {
              return EventReply::IGNORED;
            }

            model->notice.clear();

            if (result == ContentsInput::OPEN_RECENT && model->recentIndex < model->recentBooks.size()) {
              chrome->pendingOpen = model->recentBooks[model->recentIndex].path;
            } else if (result == ContentsInput::RETURN_TO_BOOK) {
              chrome->returnToBook = true;
            }

            refresh();

            return EventReply::HANDLED;
          }).flexX(1).flexY(1).framed(chrome->recentFrame, "rounded", "Recent books / Esc back").visible(false),
        ui::vbox(pane.body,
          ui::overlay(
            ui::mixedDocument(pane.text, model->sdk->source(), model->sdk->revision(), readingViewConfig(model->pageLayout, model->viewOptions.readingFocusMarker))
              .maxWidth(model->readingMaximumWidth()).flexX(1).flexY(1).visible(!model->textFile && !model->csv && (!model->comic || !model->preference.images)),
            ui::viewer(pane.bounded, model->boundedDocumentSource(),
                       bounded_ui::viewConfig(model->sourceView() ? PageLayout::ONE_PAGE : model->pageLayout,
                                              model->textFile
                                                ? std::optional(model->textFile->requestedEncoding())
                                                : std::optional<TextEncoding>{},
                                              model->boundedLanguage, model->sourceNumbersVisible(),
                                              model->boundedCodeProfile, model->sourceWrapEnabled()))
              .maxWidth(model->boundedMaximumWidth()).flexX(1).flexY(1).visible(static_cast<bool>(model->textFile)),
            ui::imageViewport(pane.image, model->pageSource).flexX(1).flexY(1)
              .visible(!model->textFile && static_cast<bool>(model->comic) && model->preference.images),
            pane.csv->describe().visible(static_cast<bool>(model->csv)),
            ui::custom<ReadingDivider>(pane.divider).width(1).flexY(1).visible(false))
              .horizontalAlign(LayoutAlign::CENTER).verticalAlign(LayoutAlign::CENTER).flexX(1).flexY(1),
          ui::label(pane.status, "Loading...").classes("reader-status")
            .framed(FrameOptions{.sides = {.top = true, .right = false, .bottom = false, .left = false}})
            .height(2).flexX(1))
          .flexX(1).flexY(1).framed(chrome->readingFrame, "rounded"))
        .flexX(1).flexY(1)).flexX(1).flexY(1);
      // clang-format on
      auto books = bookFileDialogOptions(model->sourcePath().parent_path(), readerHomeDirectory());
      FileDialogOptions folders;
      folders.mode = FileDialogMode::SELECT_DIRECTORY;
      folders.initialDirectory = books.initialDirectory;
      folders.homeDirectory = books.homeDirectory;
      return ui::overlayHost(
        std::move(body),
        ui::fileDialog(chrome->bookChooser, std::move(books),
                       [weak = std::weak_ptr(chrome), model](FileDialogResult result) {
                         if (auto owner = weak.lock()) {
                           model->resumeBookChooser = false;
                           model->bookChooserCheckpoint.reset();
                           owner->chooserFocusPending = true;
                           owner->chooserFolderFocus = false;
                           if (model->relinkSelection) {
                             auto selection = std::move(*model->relinkSelection);

                             model->relinkSelection.reset();
                             if (result.path && model->libraryState->failed) {
                               model->notice = model->libraryState->error;
                             } else if (result.path) {
                               model->relinkTicket =
                                 model->library->requestRelink(selection.book.id, selection.previous, *result.path);
                               model->notice = "Checking the selected file...";
                               model->library->start();
                             }
                           } else if (result.path) {
                             owner->pendingOpen = std::move(*result.path);
                           }
                         }
                       })
          .settings({.title = TextValue{"Open book"}}),
        ui::fileDialog(chrome->folderChooser, std::move(folders),
                       [weak = std::weak_ptr(chrome), model](FileDialogResult result) {
                         if (auto owner = weak.lock()) {
                           model->resumeFolderChooser = false;
                           model->folderChooserCheckpoint.reset();
                           owner->chooserFocusPending = true;
                           owner->chooserFolderFocus = !model->moveSelection.has_value();
                           if (model->moveSelection) {
                             auto selection = std::move(*model->moveSelection);

                             model->moveSelection.reset();
                             if (result.path) {
                               model->pendingFileMutation =
                                 BookFileMutation{selection.book, selection.previous,
                                                  *result.path / selection.previous.filename(), false};
                             }
                           } else if (result.path) {
                             auto display = fileDialogDisplayPath(*result.path);
                             ReadingModel::require(owner->libraryRoot.text().set(display).result(),
                                                   "Could not publish the selected library folder.");
                             model->selectedLibraryRoot = *result.path;
                             model->selectedLibraryRootDisplay = std::move(display);
                           }
                         }
                       }),
        ui::dialog(
          chrome->textEncodingChooser, "Text encoding",
          ui::vbox(ui::label("Suggested first; Tab for full list."),
                   ui::button(chrome->encodingPreferredButton, chrome->encodingPreferred),
                   ui::scrollArea(
                     chrome->encodingScroll, ui::menu(chrome->encodingMenu, encodingActions),
                     {.horizontal = ScrollBarPolicy::NEVER, .vertical = ScrollBarPolicy::AUTO, .focusable = false})
                     .height(9)
                     .flexX(1),
                   ui::button("Cancel",
                              [reference = chrome->textEncodingChooser, model] {
                                if (!reference.dismiss().result())
                                  model->notice = "Could not cancel the encoding chooser. Retry or press Escape.";
                              })))
          .onDismiss([model, weak = std::weak_ptr(chrome)](DialogDismissReason) {
            model->textEncodingCandidate.reset();
            model->textEncodingSuggestion.reset();
            model->notice.clear();

            if (const auto owner = weak.lock()) {
              owner->chooserFocusPending = true;
              owner->chooserFolderFocus = false;
            }
          }),
        ui::dialog(chrome->renameDialog, "Rename book",
                   ui::vbox(ui::label("Name"), ui::lineEdit(chrome->renameName, model->renameDraft).flexX(1),
                            ui::label(chrome->renameDiagnostic, model->renameError).height(3).flexX(1),
                            ui::hbox(ui::button(renameApply), ui::button("Cancel",
                                                                         [chrome] {
                                                                           ReadingModel::require(
                                                                             chrome->renameDialog.dismiss().result(),
                                                                             "Could not cancel Rename.");
                                                                         }))))
          .onDismiss([model, weak = std::weak_ptr(chrome)](DialogDismissReason) {
            model->resumeRename = false;
            if (!model->pendingFileMutation && !model->relocationTicket)
              model->renameSelection.reset();
            if (const auto owner = weak.lock()) {
              owner->chooserFocusPending = true;
              owner->chooserFolderFocus = false;
            }
          }),
        documentLinksDialog(chrome), chrome->bookmarks->description(),
        ui::dialog(
          chrome->documentInfo, "Document info",
          ui::vbox(LinearOptions{.gap = 1}, ui::label(chrome->documentInfoTitle, "").flexX(1),
                   ui::vbox(ui::label("File (Left/Right to scroll)"),
                            ui::lineEdit(chrome->documentInfoFile, "",
                                         ui::LineEditConfig{
                                           .options = {.limits = {131072, 131072, 131072, 262144}, .readOnly = true}})
                              .flexX(1)),
                   ui::vbox(ui::label("Path (Left/Right to scroll)"),
                            ui::lineEdit(chrome->documentInfoPath, "",
                                         ui::LineEditConfig{
                                           .options = {.limits = {131072, 131072, 131072, 262144}, .readOnly = true}})
                              .flexX(1)),
                   ui::hbox(ui::button("Copy path",
                                       [model, weak = std::weak_ptr(chrome)] {
                                         const auto owner = weak.lock();
                                         if (!owner)
                                           return;
                                         const auto copied = copyDocumentPath(pathText(owner->documentInfoSource));
                                         model->notice =
                                           copied == PathCopyResult::COPIED ? "Path copied."
                                           : copied == PathCopyResult::UNAVAILABLE
                                             ? "Clipboard unavailable; select the path and use terminal Copy."
                                             : "Could not copy the path.";
                                       }),
                            ui::button("Close",
                                       [weak = std::weak_ptr(chrome)] {
                                         if (const auto owner = weak.lock())
                                           ReadingModel::require(owner->documentInfo.dismiss().result(),
                                                                 "Could not close document information.");
                                       })))),
        ui::dialog(
          chrome->settingsDialog, "Settings",
          ui::vbox(ui::scrollArea(ui::vbox(ui::label(chrome->settingsTheme,
                                                     "Theme: " + std::string(themeModeName(model->themeMode))),
                                           ui::button(appearance),
                                           ui::label(chrome->settingsKeymap, "Keymap: " + std::string(keymapProfileName(
                                                                                            keymap.keys.profile()))),
                                           ui::button("Standard",
                                                      [&] {
                                                        selectKeymap(KeymapProfile::STANDARD);
                                                      }),
                                           ui::button("Vim",
                                                      [&] {
                                                        selectKeymap(KeymapProfile::VIM);
                                                      }),
                                           ui::button("Emacs",
                                                      [&] {
                                                        selectKeymap(KeymapProfile::EMACS);
                                                      }),
                                           ui::label("Reading"),
                                           ui::label(chrome->settingsLayout, model->pageLayout == PageLayout::TWO_PAGES
                                                                               ? "Pages: Two pages"
                                                                               : "Pages: One page"),
                                           ui::button("One page",
                                                      [&] {
                                                        model->selectPageLayout(PageLayout::ONE_PAGE);
                                                        refresh();
                                                      }),
                                           ui::button("Two pages",
                                                      [&] {
                                                        model->selectPageLayout(PageLayout::TWO_PAGES);
                                                        refresh();
                                                      }),
                                           ui::label(chrome->settingsReadingWidth, "Reading width"),
                                           ui::button("Reading column",
                                                      [model] {
                                                        model->selectReadingWidth(ReadingWidthMode::COLUMN);
                                                      }),
                                           ui::button("Full reading width",
                                                      [model] {
                                                        model->selectReadingWidth(ReadingWidthMode::FULL_WIDTH);
                                                      }),
                                           ui::label(chrome->settingsFocusMarker, model->viewOptions.readingFocusMarker
                                                                                    ? "Reading focus marker: On"
                                                                                    : "Reading focus marker: Off"),
                                           ui::button("Toggle reading focus marker",
                                                      [model] {
                                                        model->viewOptions.readingFocusMarker =
                                                          !model->viewOptions.readingFocusMarker;
                                                        model->saveViewOptions();
                                                      }),
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
                                           ui::label("Graphics fonts"),
#endif
#if READER_ENABLE_NATIVE_MATH
                                           ui::button(
                                             chrome->settingsFormulaFont,
                                             "Formula: " + std::string(graphicFontName(model->viewOptions.formulaFont)),
                                             [model] {
                                               model->selectGraphicFont(true);
                                             }),
#endif
#if READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
                                           ui::button(chrome->settingsLabelFont,
                                                      "Labels: " +
                                                        std::string(graphicFontName(model->viewOptions.labelFont)),
                                                      [model] {
                                                        model->selectGraphicFont(false);
                                                      }),
#endif
                                           ui::label("Book typography"),
                                           ui::button(chrome->settingsBookStyle, "Book style",
                                                      [model] {
                                                        model->bookStyle.enabled = !model->bookStyle.enabled;
                                                        model->saveBookStyle();
                                                      }),
                                           ui::button(chrome->settingsBookIndent, "First-line indent",
                                                      [model] {
                                                        model->bookStyle.firstLineCells =
                                                          (model->bookStyle.firstLineCells + 1) % 9;
                                                        model->saveBookStyle();
                                                      }),
                                           ui::button(chrome->settingsParagraphGap, "Paragraph gap",
                                                      [model] {
                                                        model->bookStyle.paragraphGapRows =
                                                          (model->bookStyle.paragraphGapRows + 1) % 3;
                                                        model->saveBookStyle();
                                                      }),
                                           ui::button(chrome->settingsHeadingGap, "Heading gap",
                                                      [model] {
                                                        model->bookStyle.headingGapRows =
                                                          (model->bookStyle.headingGapRows + 1) % 4;
                                                        model->saveBookStyle();
                                                      }),
                                           ui::button(chrome->settingsHyphenation, "Hyphenation",
                                                      [model] {
                                                        switch (model->bookStyle.hyphenation) {
                                                        case HyphenationMode::OFF:
                                                          model->bookStyle.hyphenation = HyphenationMode::AUTO;
                                                          break;
                                                        case HyphenationMode::AUTO:
                                                          model->bookStyle.hyphenation = HyphenationMode::RUSSIAN;
                                                          break;
                                                        case HyphenationMode::RUSSIAN:
                                                          model->bookStyle.hyphenation = HyphenationMode::ENGLISH;
                                                          break;
                                                        case HyphenationMode::ENGLISH:
                                                          model->bookStyle.hyphenation = HyphenationMode::OFF;
                                                          break;
                                                        }
                                                        model->saveBookStyle();
                                                      }),
                                           ui::button(chrome->settingsBookAlignment, "New book alignment",
                                                      [model] {
                                                        switch (model->bookStyle.alignment) {
                                                        case Alignment::LEFT:
                                                          model->bookStyle.alignment = Alignment::CENTER;
                                                          break;
                                                        case Alignment::CENTER:
                                                          model->bookStyle.alignment = Alignment::RIGHT;
                                                          break;
                                                        case Alignment::RIGHT:
                                                          model->bookStyle.alignment = Alignment::JUSTIFY;
                                                          break;
                                                        case Alignment::JUSTIFY:
                                                          model->bookStyle.alignment = Alignment::LEFT;
                                                          break;
                                                        }
                                                        model->saveBookStyle();
                                                      }),
                                           ui::label("Source"), ui::label(chrome->settingsSourceWidth, "Source width"),
                                           ui::button("Source column",
                                                      [model] {
                                                        model->selectSourceWidth(SourceWidthMode::COLUMN);
                                                      }),
                                           ui::button("Full source width",
                                                      [model] {
                                                        model->selectSourceWidth(SourceWidthMode::FULL_WIDTH);
                                                      }),
                                           ui::button("Source without wrapping",
                                                      [model] {
                                                        model->selectSourceWidth(SourceWidthMode::NO_WRAP);
                                                      }),
                                           ui::label(chrome->settingsSourceNumbers,
                                                     model->viewOptions.sourceLineNumbers ? "Source line numbers: On"
                                                                                          : "Source line numbers: Off"),
                                           ui::button("Toggle source line numbers",
                                                      [model] {
                                                        model->viewOptions.sourceLineNumbers =
                                                          !model->viewOptions.sourceLineNumbers;
                                                        model->saveViewOptions();
                                                      }),
                                           ui::label("Reading options"), ui::button(align), ui::button(images),
                                           ui::button(textEncoding), ui::button(fit), ui::button(zoomIn),
                                           ui::button(zoomOut)),
                                  {.horizontal = ScrollBarPolicy::NEVER,
                                   .vertical = ScrollBarPolicy::AUTO,
                                   .focusable = false})
                     .setup([&app](ManagedScene &, Node<ScrollArea> node) -> std::expected<void, ManagedError> {
                       // A modal's intrinsic measurement needs a finite viewport basis;
                       // automatic axes still shrink to the available dialog panel.
                       ReadingModel::require(setSizePolicy(app.tree(), node, SETTINGS_VIEWPORT_POLICY),
                                             "Could not size the Settings viewport.");

                       return {};
                     }),
                   ui::button("Close",
                              [weak = std::weak_ptr(chrome)] {
                                if (const auto owner = weak.lock())
                                  owner->closeSettings();
                              })))
          .onDismiss([weak = std::weak_ptr(chrome)](DialogDismissReason) {
            if (const auto owner = weak.lock()) {
              owner->chooserFocusPending = true;
              owner->chooserFolderFocus = false;
            }
          }),
        ui::themeSelector(chrome->appearanceSelector, chrome->appearanceSelection, std::move(appearanceOptions))
          .reference(chrome->appearanceDialog)
          .onDismiss([weak = std::weak_ptr(chrome)](DialogDismissReason) {
            if (const auto owner = weak.lock())
              owner->appearanceClosedPending = true;
          }));
    },
    sceneOptions);

  scene | ui::theme(readerStyleSheet(model->palette)) |
    ui::themeSelection(chrome->appearanceSelection,
                       {themeChoice(ThemeMode::AUTO, "Auto"), themeChoice(ThemeMode::LIGHT, "Light"),
                        themeChoice(ThemeMode::PAPER, "Paper"), themeChoice(ThemeMode::DARK, "Dark"),
                        themeChoice(ThemeMode::MIDNIGHT, "Midnight")}) |
    ui::onEditingFinished(chrome->opdsUrl,
                          [&](const EditingFinishedEvent &event) {
                            if (event.reason == EditingFinishedReason::ENTER && event.result && event.result->commit &&
                                event.result->commit->snapshot)
                              saveCatalogue(event.result->commit->snapshot->value);
                          }) |
    ui::onEditingFinished(chrome->opdsSearch,
                          [&](const EditingFinishedEvent &event) {
                            if (event.reason == EditingFinishedReason::ENTER && event.result && event.result->commit &&
                                event.result->commit->snapshot)
                              searchOpds(event.result->commit->snapshot->value);
                          }) |
    ui::onTextEdited(chrome->opdsName,
                     [model] {
                       model->catalogueSavePending = false;
                     }) |
    ui::onTextEdited(chrome->opdsUrl,
                     [model] {
                       model->catalogueSavePending = false;
                     }) |
    ui::onTextEdited(chrome->libraryFilter,
                     [&] {
                       chrome->libraryFilterChanged = true;
                     }) |
    ui::onEditingFinished(chrome->renameName,
                          [model](const EditingFinishedEvent &event) {
                            if (event.reason == EditingFinishedReason::ENTER && event.result && event.result->commit &&
                                event.result->commit->snapshot) {
                              model->renameDraft = event.result->commit->snapshot->value;
                              model->renameSubmit = true;
                            }
                          }) |
    ui::onEditingFinished(chrome->libraryRoot,
                          [&](const EditingFinishedEvent &event) {
                            if (event.reason == EditingFinishedReason::ENTER && event.result && event.result->commit &&
                                event.result->commit->snapshot) {
                              addLibraryRoot(event.result->commit->snapshot->value);
                            }
                          }) |
    ui::onEditingFinished(path, [&](const EditingFinishedEvent &event) {
      if (event.reason == EditingFinishedReason::ENTER &&
          (event.outcome == EditingFinishedOutcome::APPLIED || event.outcome == EditingFinishedOutcome::UNCHANGED)) {
        if (event.result && event.result->commit && event.result->commit->snapshot) {
          // The receipt owns exactly the Enter submission. Reading or rewriting
          // the live draft here is rejected by the editor's mutation boundary.
          openPath(event.result->commit->snapshot->value);
        } else {
          model->notice = "Could not capture submitted book path.";
        }

        refresh();
      }
    });

  scene.applicationOptions([&] {
    return native.application;
  });
  if (auto result = scene.prepareChecked(); !result) {
    throw ReaderError(ErrorCode::IO_ERROR, managedFailureText(result.error()));
  }

  auto managed = scene.managed();
  const auto size = terminal->size();

  if (!managed || !application || !size) {
    throw ReaderError(ErrorCode::IO_ERROR, "Portals scene did not publish its application.");
  }

  themeScene = &managed->get();
  LibraryBinding libraryBinding(*application, model, chrome);
  OpdsBinding opdsBinding(*application, model, chrome);
  BookCardBinding cardBinding(*application, model, chrome);

  chrome->layout(*application, *size);
  search->resume();
  boundedSearch->resume();
  if (model->cardVisible) {
    ReadingModel::require(chrome->cardText.focus(), "Could not restore book details focus.");
  } else if (model->libraryVisible) {
    if (model->opdsVisible)
      model->opds->start();
    else
      model->library->start();
    ReadingModel::require(chrome->libraryPane.focus(), "Could not focus library results.");
  } else if (model->resumeSettings || model->resumeAppearance || model->resumeBookChooser ||
             model->resumeFolderChooser || model->resumeRename || model->resumeDocumentInfo.has_value()) {
    // The modal has no focus identity yet. Restore its visible return surface
    // until completedLayout can reopen it with valid host geometry.
    chrome->focusAfterChooser(*application);
  } else
    switch (model->resumeFocus) {
    case ReadingModel::ResumeFocus::PATH:
      model->pathEditor = true;
      chrome->layout(*application, *size);
      ReadingModel::require(path.focus(), "Could not restore path focus.");
      break;
    case ReadingModel::ResumeFocus::MENU:
      ReadingModel::require(chrome->commandsVisible() ? chrome->menu.focus() : pane.focus(),
                            "Could not restore menu focus.");
      break;
    case ReadingModel::ResumeFocus::CONTENTS:
      if (model->contents && !model->recentVisible)
        ReadingModel::require(chrome->contentsPane.focus(), "Could not restore contents focus.");
      else
        ReadingModel::require(pane.focus(), "Could not focus reading pane.");
      break;
    case ReadingModel::ResumeFocus::RECENT:
      if (model->recentVisible)
        ReadingModel::require(chrome->recentPane.focus(), "Could not restore recent focus.");
      else
        ReadingModel::require(pane.focus(), "Could not focus reading pane.");
      break;
    case ReadingModel::ResumeFocus::SEARCH:
      if (!model->resumeSearch && !model->resumeBoundedSearch)
        ReadingModel::require(pane.focus(), "Could not focus reading pane.");
      break;
    case ReadingModel::ResumeFocus::BOOK:
      ReadingModel::require(model->recentVisible        ? chrome->recentPane.focus()
                            : model->fullPageContents() ? chrome->contentsPane.focus()
                                                        : pane.focus(),
                            "Could not focus reading pane.");
      break;
    }

  auto checkpoint = [&] {
    chrome->bookmarks->checkpoint();
    // Keep an earlier intent if another resize retires this scene before its modal opens.
    if (chrome->bookChooser.opened()) {
      model->bookChooserCheckpoint =
        ReadingModel::require(chrome->bookChooser.checkpoint(), "Could not retain the book chooser across resize.");
      model->resumeBookChooser = true;
    }

    if (chrome->folderChooser.opened()) {
      model->folderChooserCheckpoint =
        ReadingModel::require(chrome->folderChooser.checkpoint(), "Could not retain the folder chooser across resize.");
      model->resumeFolderChooser = true;
    }

    if (chrome->renameDialog.opened().value_or(false)) {
      model->renameDraft = chrome->renameName.text().get().value_or(model->renameDraft);
      model->resumeRename = true;
    }

    if (chrome->documentInfo.opened().value_or(false)) {
      const auto focused = application->router().focused();

      model->resumeDocumentInfo = DocumentInfoRequest{chrome->documentInfoCaption, chrome->documentInfoSource,
                                                      focused && *focused == chrome->documentInfoPath.node()};
    }

    model->resumeSettings = model->resumeSettings || chrome->settingsDialog.opened().value_or(false);
    model->resumeAppearance =
      model->resumeAppearance || chrome->appearanceDialog.opened().value_or(false) || chrome->appearanceRequested;
    model->libraryRootDraft = chrome->libraryRoot.text().get().value_or("");
    model->opdsUrlDraft = chrome->opdsUrl.text().get().value_or("");
    model->opdsNameDraft = chrome->opdsName.text().get().value_or("");
    model->opdsSearchDraft = chrome->opdsSearch.text().get().value_or("");
    model->pathDraft = path.text().get().value_or(pathText(model->sourcePath()));
    model->commandSidebar = chrome->sidebar;
    model->compactCommands = chrome->compactCommands;
    const auto focused = application->router().focused();
    model->resumeFocus = ReadingModel::ResumeFocus::BOOK;
    if (focused && *focused == path.node())
      model->resumeFocus = ReadingModel::ResumeFocus::PATH;
    else if (focused && *focused == chrome->menu.node())
      model->resumeFocus = ReadingModel::ResumeFocus::MENU;
    else if (focused && *focused == chrome->contentsPane.node())
      model->resumeFocus = ReadingModel::ResumeFocus::CONTENTS;
    else if (focused && *focused == chrome->recentPane.node())
      model->resumeFocus = ReadingModel::ResumeFocus::RECENT;
    else if (focused && *focused == search->bar.editor().node())
      model->resumeFocus = ReadingModel::ResumeFocus::SEARCH;
    else if (focused && *focused == boundedSearch->bar.editor().node())
      model->resumeFocus = ReadingModel::ResumeFocus::SEARCH;
  };
  ReaderScene prepared(managed->get(), pane, model, chrome, search, boundedSearch, synchronizeCommands, native.cell,
                       checkpoint, &keymap.keys, invokeCommand);
  const auto result = managed->get().run(prepared, *terminal);
  if (!result) {
    if (reopenForGeometryChange(result.error())) {
      return true;
    }

    throw ReaderError(ErrorCode::IO_ERROR, managedFailureText(result.error()) +
                                             (model->failureDetail.empty() ? "" : " " + model->failureDetail));
  }

  return false;
}
} // namespace

int runReader(const ReaderOptions &options) {
  if (options.comicWheelLines < 1 || options.comicWheelLines > MAX_COMIC_WHEEL_LINES) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Comic wheel lines must be between 1 and 20");
  }

  auto pool = ReadingModel::require(BackgroundPool::create({.workers = READER_BACKGROUND_WORKERS, .pending = 2}),
                                    "Could not start Reader workers.");
  auto budget = ReadingModel::require(
    SourceBudget::create({.maxBytes = options.memoryMiB * 1024 * 1024, .maxConsumers = READER_SOURCE_CONSUMERS}),
    "Could not create Reader's shared memory budget.");
  RasterOptions limits;
  limits.max_pixels = Limits{}.maxImagePixels;
  limits.max_resource_bytes = limits.max_pixels * 3;
  limits.max_resident_bytes = options.pageCacheMiB * 1024 * 1024;
  limits.max_copy_work = limits.max_resource_bytes * 2;
  limits.budget = budget;

  auto resources = std::make_shared<RasterContext>(
    ReadingModel::require(RasterContext::create(limits), "Could not create Reader image resources."));
  auto model = std::make_shared<ReadingModel>(options, budget, resources);

  KeymapSelection keymap(options);
  keymap.reload(*model, false);

  // A changed native grid retires the old scene and terminal before negotiating another owner.
  // Domain book/position state survives, while stale workers retain only their revoked SDK scope.
  while (runReaderSession(options, model, *pool, resources, budget, keymap)) {
    model->pageChanged = true;
  }

  // Scene renegotiation keeps the same book and executor; retire its source
  // jobs only when the application actually leaves the session loop.
  if (model->sdk)
    (void)model->sdk->cancelCode();
  pool->requestStop();
  pool->join();
  return 0;
}
} // namespace reader
