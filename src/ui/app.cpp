// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "search_source.hpp"

#include <algorithm>
#include <cmath>
#include <concepts>
#include <format>
#include <functional>
#include <limits>
#include <portals/background.hpp>
#include <portals/layout_snapshot.hpp>
#include <portals/ui.hpp>
#include <portals/ui_image_viewport.hpp>
#include <portals/ui_mixed_document.hpp>
#include <portals/ui_model_find.hpp>
#include <portals/ui_style.hpp>
#include <reader/app.hpp>
#include <reader/comic.hpp>
#include <reader/image.hpp>
#include <reader/page_view.hpp>
#include <reader/paged_book.hpp>
#include <reader/portals_document.hpp>
#include <reader/portals_page.hpp>
#include <reader/portals_terminal.hpp>
#include <reader/recent.hpp>
#include <type_traits>

namespace reader {
namespace {
using namespace portals;
constexpr MixedDocumentViewConfig DOCUMENT_VIEW{.imageMaxWidth = 1280, .imageUpscale = false, .imageCentered = true};
// MixedDocumentView reserves one widget column for its keyboard-focus gutter.
constexpr int DOCUMENT_FOCUS_GUTTER = 1;
constexpr int PAGE_OVERLAP = 2;
constexpr int TEXT_WHEEL_LINES = 3;
constexpr unsigned MAX_CONTENTS_DEPTH = 12;
constexpr std::size_t COMMAND_CAPTION_COLUMNS = 14;
constexpr std::size_t MAX_HISTORY = 128;

constexpr int documentViewportColumns(int textColumns) {
  const auto maxTextColumns = std::numeric_limits<int>::max() - DOCUMENT_FOCUS_GUTTER;

  return std::min(textColumns, maxTextColumns) + DOCUMENT_FOCUS_GUTTER;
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

CellStyle paperStyle() {
  return {.foreground = RgbColor{216, 222, 233}, .background = RgbColor{46, 52, 64}};
}

CellStyle navigationSelectionStyle() {
  return {.foreground = RgbColor{46, 52, 64}, .background = RgbColor{136, 192, 208}, .bold = true};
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

// Reader retains book/navigation state; SDK views own viewport layout and raster preparation.
class ReadingModel {
public:
  ReadingModel(const ReaderOptions &options, std::shared_ptr<SourceBudget> budget,
               std::shared_ptr<RasterContext> raster)
      : budget_(std::move(budget)), raster_(std::move(raster)), options_(options) {
    if (options.state) {
      store_.emplace(options.stateDirectory);
      recentStore_.emplace(options.stateDirectory);
    }

    auto metadata =
      require(budget_->reserve({.bytes = SourceBudget::ROOT_METADATA_BYTES}), "Could not admit the page-cache ledger.");
    auto decoded = require(
      SourceBudget::create({.maxBytes = options.pageCacheMiB * 1024 * 1024 + SourceBudget::ROOT_METADATA_BYTES}),
      "Could not create the page-cache ledger.");
    auto owner = std::make_shared<DecodedBudgetOwner>(std::move(metadata), std::move(decoded));
    decodedBudget_ = std::shared_ptr<SourceBudget>(owner, owner->budget.get());

    pathDraft = pathText(options.book);
    open(options.book);
  }

  void open(const std::filesystem::path &path) {
    std::shared_ptr<const PageSource> nextComic;
    auto next = std::make_unique<Document>();

    if (isPagedPath(path)) {
      ComicLimits comicLimits;
      comicLimits.maxPageBytes = options_.pageMiB * 1024 * 1024;
      nextComic = openPagedBook(path, comicLimits, options_.pdf, options_.djvu);
      next->source = nextComic->sourcePath();
      next->title = nextComic->title();
      next->format = nextComic->format();
    } else {
      *next = loadBook(path, {}, options_.load);
      highlightCode(*next, options_.syntax);
    }

    std::optional<ReadingPosition> restored;
    std::string warning;

    if (options_.state) {
      try {
        restored = positionStoreFor(*next).load(next->source);
      } catch (const ReaderError &error) {
        warning = error.what();
      }
    }

    if (nextComic && restored && restored->comicFingerprint != nextComic->fingerprint()) {
      restored.reset();
    }

    auto nextPreference = restored.value_or(ReadingPosition{});
    if (options_.columns)
      nextPreference.columns = *options_.columns;
    if (options_.alignment)
      nextPreference.alignment = *options_.alignment;
    if (!options_.images)
      nextPreference.images = false;

    std::size_t nextPage{};
    if (nextComic && restored) {
      const auto entries = nextComic->pages();
      const auto found = std::ranges::find(entries, restored->pageId, &PageInfo::id);
      nextPage = found != entries.end() ? static_cast<std::size_t>(found - entries.begin())
                                        : std::min(restored->anchor.block, entries.size() - 1);
    }

    auto nextSdk = require(PortalsDocument::create(std::move(next), budget_, raster_), "Could not admit the book.");
    require(nextSdk.setPresentation({nextPreference.alignment, nextPreference.images, {}}),
            "Could not set book presentation.");
    auto nextPageSource =
      require(createPortalsPage(nextComic, nextPage, budget_, raster_, pageLimits(), tileLimits(), decodedBudget_),
              "Could not admit the page source.");
    std::optional<MixedAnchor> nextAnchor;

    if (!nextComic && !nextSdk.document()->blocks.empty()) {
      const auto block = std::min(nextPreference.anchor.block, nextSdk.document()->blocks.size() - 1);
      // Legacy conversion belongs to explicit loading, before publication. Frame hooks never scan a paragraph.
      if (nextPreference.textByteOffset) {
        auto exact = nextSdk.verifiedAnchor(block, *nextPreference.textByteOffset);
        if (exact) {
          nextAnchor = *exact;
        } else if (exact.error() == SourceError::INVALID_CURSOR || exact.error() == SourceError::ROW_NOT_FOUND) {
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

    save();
    comic = std::move(nextComic);
    comicPage = nextPage;
    sdk = std::move(nextSdk);
    pageSource = std::move(nextPageSource);
    document = sdk->document();
    preference = std::move(nextPreference);
    comicView = preference.pageView;
    currentText = nextAnchor;
    pendingReveal = nextAnchor;
    pendingRows = 0;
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
    unavailableImagesWarned = false;
    notice = std::move(warning);
    hasText = hasInternalLinks = false;
    hasIllustrations = static_cast<bool>(comic);

    for (const auto &block : document->blocks) {
      if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
        for (const auto &span : paragraph->spans) {
          hasText = hasText || span.text.find_first_not_of(" \t\r\n") != std::string::npos;
          hasInternalLinks = hasInternalLinks || (!span.link.empty() && document->anchors.contains(span.link));
        }
      } else {
        hasIllustrations = true;
      }
    }

    if (recentStore_) {
      try {
        recentStore_->remember(document->source, document->title, document->format);
        recentBooks = recentStore_->load();
      } catch (const ReaderError &error) {
        notice = std::string("Recent books: ") + error.what();
      }
    }

    ++bookGeneration;
    unsaved = true;
  }

  template <class T, class E> static T require(std::expected<T, E> result, const char *message) {
    if (!result)
      throw ReaderError(ErrorCode::IO_ERROR, message);
    if constexpr (!std::is_void_v<T>)
      return std::move(*result);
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

  int wheelLines() const noexcept {
    return comic ? options_.comicWheelLines : TEXT_WHEEL_LINES;
  }

  ReadingPosition bookmark() const {
    auto value = preference;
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
    if (comic) {
      comicPageBy(static_cast<long long>(value.anchor.block) - static_cast<long long>(comicPage));
      comicView = value.pageView;
      pendingComicFraction = value.anchor.fraction;
      pageChanged = true;
    } else if (!document->blocks.empty()) {
      pendingReveal =
        require(sdk->anchor(value.anchor.block, value.textByteOffset.value_or(0)), "Could not restore text history.");
      if (auto *image = std::get_if<MixedImagePosition>(&pendingReveal->position)) {
        image->fraction =
          static_cast<std::uint32_t>(std::clamp(value.anchor.fraction, 0.0, 1.0) * MixedImagePosition::IMAGE_END);
      }
    }
    unsaved = true;
  }

  void remember() {
    if (history.size() == MAX_HISTORY)
      history.erase(history.begin());
    history.push_back(bookmark());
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
    auto source = require(createPortalsPage(comic, next, budget_, raster_, pageLimits(), tileLimits(), decodedBudget_),
                          "Could not admit the next page.");
    pageSource = std::move(source);
    comicPage = next;
    comicView.offsetX = comicView.offsetY = 0;
    pendingPan = {};
    settingsChanged = false;
    resetPagePan = false;
    pendingComicFraction.reset();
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
      comicPageBy(amount > 0 ? 1 : -1);
    } else if (comicReady && comicPlacement) {
      if ((amount < 0 && comicPlacement->atTop) || (amount > 0 && comicPlacement->atBottom)) {
        const auto previous = comicPage;
        comicPageBy(amount > 0 ? 1 : -1);
        if (previous != comicPage && amount < 0)
          pendingComicFraction = 1;
      } else {
        pendingPan.y += std::clamp<long long>(amount, -4096, 4096) * comicCell.height;
        comicReady = false;
      }
    }
  }

  void panComic(int horizontal, int vertical) {
    if (comic && comicReady) {
      pendingComicFraction.reset();
      pendingPan.x += horizontal;
      pendingPan.y += vertical;
      comicReady = false;
    }
  }

  void zoomComic(int direction) {
    if (!comic)
      return;
    pendingComicFraction.reset();
    comicView.zoomPercent = std::clamp(comicView.zoomPercent + direction * 25, 25, 800);
    comicReady = false;
    settingsChanged = unsaved = true;
  }

  void fitComic() {
    if (!comic)
      return;
    pendingComicFraction.reset();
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
    if (fullPageContents()) {
      tocIndex = end && contentsCount() ? contentsCount() - 1 : 0;
      return;
    }
    if (comic) {
      comicPageBy(end ? static_cast<long long>(comic->pages().size()) : -static_cast<long long>(comic->pages().size()));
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
    if (!hasText)
      return;
    preference.alignment = static_cast<Alignment>((static_cast<int>(preference.alignment) + 1) % 4);
    notice.clear();
    dirty = unsaved = true;
  }

  void toggleImages() {
    if (!hasIllustrations)
      return;
    preference.images = !preference.images;
    notice.clear();
    dirty = unsaved = true;
  }

  void save() {
    if (!document || !options_.state || !unsaved)
      return;
    try {
      positionStoreFor(*document).save(document->source, bookmark());
      unsaved = false;
    } catch (const ReaderError &error) {
      notice = std::string("Position not saved: ") + error.what();
    }
  }

  std::shared_ptr<const PageSource> comic;
  std::optional<PortalsDocument> sdk;
  std::shared_ptr<ImageViewportSource> pageSource;
  std::shared_ptr<const Document> document;
  std::size_t comicPage{}, pageRows{1}, tocIndex{}, recentIndex{};
  PageViewSettings comicView;
  PixelSize comicCell{1, 1};
  std::optional<ImageViewportPlacement> comicPlacement;
  bool comicReady{}, pageChanged{}, settingsChanged{}, resetPagePan{};
  double comicFraction{};
  std::optional<double> pendingComicFraction;
  ImageViewportPan pendingPan;
  ReadingPosition preference;
  std::optional<MixedAnchor> currentText, pendingReveal;
  std::int64_t pendingRows{};
  std::optional<bool> selectLink;
  bool followLink{};
  std::uint64_t bookGeneration{}, presentation{};
  bool contents{}, contentsSidebar{}, dirty{true}, unsaved{}, recentVisible{};
  bool hasText{}, hasIllustrations{}, hasInternalLinks{};
  std::vector<RecentBook> recentBooks;
  std::vector<ReadingPosition> history;
  std::string selectedLink, notice, pathDraft, lastSearchQuery;
  bool resumeSearch{}, commandSidebar{true}, compactCommands{};
  std::optional<ReadingPosition> searchOrigin;
  bool searchOriginContents{};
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

private:
  PositionStore positionStoreFor(const Document &book) const {
    auto directory = store_->directory();
    if (book.format == BookFormat::HTML)
      directory /= "html-v1-" + std::to_string(static_cast<unsigned>(options_.load.textEncoding));
    else if (book.format == BookFormat::MARKDOWN)
      directory /= "markdown-v1-" + std::to_string(static_cast<unsigned>(options_.load.textEncoding));
    else if (book.format == BookFormat::TEXT)
      directory /= std::format("text-v1-{}-{}", static_cast<unsigned>(options_.load.textEncoding),
                               static_cast<unsigned>(options_.load.textMode));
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
  std::optional<PositionStore> store_;
  std::optional<RecentStore> recentStore_;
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
    return model_->comic && model_->preference.images ? Node<Widget>{image.node()} : Node<Widget>{text.node()};
  }

  std::expected<void, ManagedError> focus() const {
    return model_->comic && model_->preference.images ? image.focus() : text.focus();
  }

  ui::Ref<MixedDocumentView> text;
  ui::Ref<ImageViewport> image;
  ui::Ref<Column> body;
  ui::Ref<Label> status;

private:
  std::shared_ptr<ReadingModel> model_;
};

enum class ContentsInput {
  IGNORED,
  CHANGED,
  RETURN_TO_BOOK,
  OPEN_RECENT
};

// Only the visible viewport is retained; a large contents list creates no actions.
class ContentsPane final : public SizedWidget {
public:
  explicit ContentsPane(std::shared_ptr<ReadingModel> model, bool recent = false)
      : SizedWidget(DEFAULT_VIEWPORT_POLICY), recent_(recent), model_(std::move(model)) {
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
    selected_ = {};
    visible_ = geometry.valid ? geometry.surface.intersection(geometry.clip) : CellRect{};
    background_ = computedStyle() ? computedStyle()->normal : paperStyle();
    selectedStyle_ = navigationSelectionStyle();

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
    const auto add = [&](CellPoint point, std::string_view bytes, CellStyle style, int columns) {
      if (columns <= 0) {
        return;
      }

      auto text = GraphemeText::from(sanitizeText(bytes), policy);

      if (!text) {
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid contents text.");
      }

      const auto prefix = text->clipPrefix(columns);
      auto clipped = GraphemeText::from(text->bytes().substr(0, prefix.byte_end), policy);

      if (!clipped) {
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid clipped contents text.");
      }

      runs_.push_back({point, std::move(*clipped), style});
    };

    rows_ = static_cast<std::size_t>(std::max(0, size.height - 1));

    if (total != 0) {
      selection() = std::min(selection(), total - 1);

      if (selection() < first_) {
        first_ = selection();
      } else if (rows_ != 0 && selection() - first_ >= rows_) {
        first_ = selection() - rows_ + 1;
      }

      first_ = std::min(first_, total > rows_ ? total - rows_ : 0);
    } else {
      first_ = 0;
    }

    for (std::size_t row = 0; row < rows_ && first_ + row < total; ++row) {
      const auto index = first_ + row;
      std::string comicTitle;
      std::string_view title;
      unsigned depth{};

      if (recent_) {
        const auto &entry = model_->recentBooks[index];
        const auto bytes = entry.path.generic_u8string();

        comicTitle = entry.title + " | " + std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        title = comicTitle;
      } else if (model_->comic) {
        comicTitle = model_->pageContentsTitle(index);
        depth = model_->pageContentsDepth(index);
        title = comicTitle;
      } else {
        const auto &entry = model_->document->contents[index];

        title = entry.title;
        depth = entry.depth;
      }

      const auto indent = std::min(static_cast<int>(std::min(depth, MAX_CONTENTS_DEPTH)) * 2, size.width / 2);
      const CellPoint point{origin.x + indent, origin.y + static_cast<int>(row)};
      const bool selected = index == selection();

      if (selected) {
        selected_ = rect({origin.x, point.y}, {size.width, 1});
      }

      add({origin.x, point.y}, selected ? ">" : " ", selected ? selectedStyle_ : background_, 1);
      add({point.x + 2, point.y}, title, selected ? selectedStyle_ : background_, size.width - indent - 2);
    }

    if (recent_ && total == 0) {
      add(origin, "No recent books. F2 commands; Esc back.", background_, size.width);
    }

    auto footerStyle = background_;

    footerStyle.foreground = RgbColor{136, 192, 208};
    add(
      {origin.x, origin.y + size.height - 1},
      (recent_ && !model_->notice.empty())
        ? model_->notice
        : std::format("{}/{} | Enter {} | F2 commands", total ? selection() + 1 : 0, total, recent_ ? "open" : "read"),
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
    // Prepared coordinates/rows belong to exactly one owning book generation.
    if (generation_ != model_->bookGeneration || (recent_ ? !model_->recentVisible : !model_->contents)) {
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
        if (recent_) {
          return count() ? ContentsInput::OPEN_RECENT : ContentsInput::CHANGED;
        }

        model_->activateContents();

        return ContentsInput::RETURN_TO_BOOK;
      case Action::CANCEL:
        if (recent_) {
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

      if (mouse->action == MouseAction::PRESS && mouse->button == MouseButton::LEFT) {
        const auto row = static_cast<std::size_t>(mouse->row - visible_.origin().y);

        if (row < rows_ && first_ + row < count()) {
          selection() = first_ + row;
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
  std::size_t &selection() {
    return recent_ ? model_->recentIndex : model_->tocIndex;
  }

  std::size_t count() const {
    return recent_ ? model_->recentBooks.size() : model_->contentsCount();
  }

  void move(long long amount) {
    if (count()) {
      selection() = static_cast<std::size_t>(
        std::clamp<long long>(static_cast<long long>(selection()) + amount, 0, static_cast<long long>(count() - 1)));
    }
  }

  bool recent_{};
  std::shared_ptr<ReadingModel> model_;
  CellRect bounds_, visible_, selected_;
  CellStyle background_{paperStyle()}, selectedStyle_{paperStyle()};
  std::vector<PaintRun> runs_;
  std::size_t first_{}, rows_{};
  std::uint64_t generation_{};
  double wheel_{};
};

// One command catalog serves a desktop sidebar and a full-width compact view.
class ReaderChrome {
public:
  explicit ReaderChrome(std::shared_ptr<ReadingModel> model) : pane(model), model_(std::move(model)) {
    sidebar = model_->commandSidebar;
    compactCommands = model_->compactCommands;
  }

  ui::Ref<Border> readingFrame;
  ui::Ref<Column> commandContainer;
  ui::Ref<Border> contentsFrame;
  ui::Ref<ContentsPane> contentsPane;
  ui::Ref<ContentsPane> recentPane;
  ui::Ref<Border> recentFrame;
  std::optional<std::filesystem::path> pendingOpen;
  std::function<void(const std::filesystem::path &)> openBook;
  ui::Ref<ScrollArea> commandScroll;
  ui::Ref<Menu> menu;
  ReaderPane pane;
  std::vector<ui::ActionRef> menuActions;
  bool sidebar{true};
  bool compactCommands{};
  bool returnToBook{};

  void layout(Application &app, CellSize size) {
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

    commandsVisible_ = showCommands;
  }

  bool commandsVisible() const noexcept {
    return commandsVisible_;
  }

  void read(Application &app) {
    model_->recentVisible = false;
    compactCommands = false;
    layout(app, viewport_);
  }

  void showRecent(Application &app) {
    model_->reloadRecent();
    model_->notice.clear();
    model_->recentVisible = true;
    layout(app, viewport_);
    checkFocus(recentPane.focus());
  }

  void showContents(Application &app) {
    model_->recentVisible = false;
    if (model_->contentsCount() == 0) {
      return;
    }

    model_->notice.clear();
    model_->contents = true;
    compactCommands = false;
    sidebar = true;
    layout(app, viewport_);
    checkFocus(contentsPane.focus());
  }

  void toggle(Application &app) {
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
    } else {
      compactCommands = !compactCommands;
    }

    layout(app, viewport_);
    checkFocus(commandsVisible_ ? menu.focus() : pane.focus());
  }

  void serviceInput(Application &app) {
    if (pendingOpen) {
      auto path = std::move(*pendingOpen);

      pendingOpen.reset();
      openBook(path);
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

  std::expected<void, TreeError> revealSelection(Application &app, const LayoutSnapshot &snapshot) {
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
    if (!model_->hasText) {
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
    if (!model_->resumeSearch || !model_->hasText)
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
    const auto *key = std::get_if<KeyEvent>(&event);

    if (!visible_ || !key || key->action == KeyAction::RELEASE) {
      return false;
    }

    if (key->key == InputKey::F3 && !key->modifiers.alt && !key->modifiers.control) {
      navigate(key->modifiers.shift);

      return true;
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

// Scene hooks coordinate domain intents; SDK activities perform all viewport preparation.
class ReaderScene final : public ApplicationScene {
public:
  ReaderScene(ManagedScene &managed, ReaderPane pane, std::shared_ptr<ReadingModel> model,
              std::shared_ptr<ReaderChrome> chrome, std::shared_ptr<BookSearch> search,
              std::function<void()> synchronizeCommands, PixelSize cell, std::function<void()> checkpoint)
      : managed_(managed), pane_(std::move(pane)), model_(std::move(model)), chrome_(std::move(chrome)),
        search_(std::move(search)), synchronizeCommands_(std::move(synchronizeCommands)),
        checkpoint_(std::move(checkpoint)) {
    model_->comicCell = cell;
  }

  std::expected<void, TreeError> prepare(Application &app, CellSize size) override {
    chrome_->layout(app, size);
    service(app);
    synchronizeCommands_();
    return managed_.prepare(app, size);
  }

  std::expected<bool, TreeError> input(Application &app, const InputEvent &event) override {
    if (search_->input(event))
      return true;
    const auto focused = app.router().focused();
    const bool bookFocus = focused && *focused == pane_.node();

    if (bookFocus) {
      if (const auto *text = std::get_if<TextInputEvent>(&event);
          text && !text->modifiers.alt && !text->modifiers.control) {
        if (model_->comic && (text->scalar == U'+' || text->scalar == U'=' || text->scalar == U'-')) {
          model_->zoomComic(text->scalar == U'-' ? -1 : 1);
          return true;
        }
        if (text->scalar == U' ') {
          model_->move(static_cast<long long>(
            std::max<std::size_t>(1, model_->pageRows > PAGE_OVERLAP ? model_->pageRows - PAGE_OVERLAP : 1)));
          return true;
        }
      }
      if (const auto *key = std::get_if<KeyEvent>(&event); key && key->action != KeyAction::RELEASE &&
                                                           !key->modifiers.alt && !key->modifiers.control &&
                                                           !key->modifiers.shift) {
        switch (key->key) {
        case InputKey::UP:
          model_->move(-1);
          return true;
        case InputKey::DOWN:
          model_->move(1);
          return true;
        case InputKey::PAGE_UP:
          if (model_->comic)
            model_->comicPageBy(-1);
          else
            model_->move(-static_cast<long long>(
              std::max<std::size_t>(1, model_->pageRows > PAGE_OVERLAP ? model_->pageRows - PAGE_OVERLAP : 1)));
          return true;
        case InputKey::PAGE_DOWN:
          if (model_->comic)
            model_->comicPageBy(1);
          else
            model_->move(static_cast<long long>(
              std::max<std::size_t>(1, model_->pageRows > PAGE_OVERLAP ? model_->pageRows - PAGE_OVERLAP : 1)));
          return true;
        case InputKey::HOME:
          model_->edge(false);
          return true;
        case InputKey::END:
          model_->edge(true);
          return true;
        case InputKey::ENTER:
          model_->activate();
          return true;
        default:
          break;
        }
      }
    }

    if (const auto *mouse = std::get_if<MouseInputEvent>(&event);
        mouse && readingBounds_.contains({mouse->column, mouse->row}) && mouse->action == MouseAction::SCROLL &&
        (mouse->button == MouseButton::WHEEL_UP || mouse->button == MouseButton::WHEEL_DOWN)) {
      wheel_ += mouse->wheelDelta * model_->wheelLines() * (mouse->button == MouseButton::WHEEL_UP ? -1 : 1);
      const auto rows = static_cast<long long>(std::clamp(wheel_, -4096.0, 4096.0));
      wheel_ -= static_cast<double>(rows);
      if (rows)
        model_->move(rows);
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
    if (auto result = managed_.prepareViews(app, snapshot); !result)
      return result;
    if (auto result = chrome_->revealSelection(app, snapshot); !result)
      return result;
    search_->validate();

    for (const auto node : {chrome_->recentPane.node(), chrome_->contentsPane.node()}) {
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

    const auto geometry = snapshot.geometry(pane_.node());
    if (!geometry)
      return std::unexpected(geometry.error());
    readingBounds_ = geometry->visible ? geometry->geometry.surface.intersection(geometry->geometry.clip) : CellRect{};
    model_->pageRows = static_cast<std::size_t>(std::max(1, readingBounds_.size().height));
    return {};
  }

  std::expected<void, TreeError> completedLayout(Application &app) override {
    return managed_.completedLayout(app);
  }

  std::expected<void, TreeError> afterDispatch(Application &app) override {
    chrome_->serviceInput(app);
    synchronize(app);
    search_->service();
    service(app);
    model_->save();
    return managed_.afterDispatch(app);
  }

  bool hasPendingLayout() const noexcept override {
    return managed_.hasPendingLayout();
  }

  void stop(Application &app) override {
    checkpoint_();
    search_->checkpoint();
    synchronize(app);
    model_->save();
    managed_.stop(app);
  }

private:
  template <class T, class E> static T require(std::expected<T, E> value, const char *message) {
    return ReadingModel::require(std::move(value), message);
  }

  static ImageViewportMode pageMode(PageFit fit) {
    return fit == PageFit::PAGE    ? ImageViewportMode::FIT_PAGE
           : fit == PageFit::WIDTH ? ImageViewportMode::FIT_WIDTH
                                   : ImageViewportMode::ACTUAL_SIZE;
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
    }
    return fresh;
  }

  void service(Application &app) {
    const bool newBook = generation_ != model_->bookGeneration;
    if (newBook) {
      // Fluent frame sizing belongs to the outer Border. The inner Column must
      // fill that allocation instead of measuring only its one-row status label.
      require(setSizePolicy(app.tree(), pane_.body.node(), DEFAULT_VIEWPORT_POLICY),
              "Could not allocate the reading body.");
      require(setMixedDocumentModel(managed_, pane_.text.node(), model_->sdk->source(), model_->sdk->revision()),
              "Could not bind the book viewport.");
      require(app.tree().setVisible(pane_.text.node(), !model_->comic || !model_->preference.images),
              "Could not arrange the text viewport.");
      require(app.tree().setVisible(pane_.image.node(), static_cast<bool>(model_->comic) && model_->preference.images),
              "Could not arrange the page viewport.");
      SizePolicy textPolicy = DEFAULT_VIEWPORT_POLICY;
      textPolicy.width.maximum = documentViewportColumns(model_->preference.columns);
      require(setSizePolicy(app.tree(), pane_.text.node(), textPolicy), "Could not update the reading width.");
      generation_ = model_->bookGeneration;
      lastDocumentError_.reset();
      lastPageError_.reset();
      wheel_ = 0;
      model_->pageChanged = true;
    }

    PortalsDocumentPresentation presentation{model_->preference.alignment, model_->preference.images, {}};
    if (model_->searchMatch)
      presentation.selection = PortalsTextSelection{static_cast<std::size_t>(model_->searchMatch.rowId().value - 1),
                                                    model_->searchMatch.begin(), model_->searchMatch.end()};
    if (model_->sdk->presentation() != presentation) {
      const auto anchor = model_->pendingReveal ? model_->pendingReveal : model_->currentText;
      const auto revision = require(model_->sdk->setPresentation(presentation), "Could not update book presentation.");
      require(setMixedDocumentModel(managed_, pane_.text.node(), model_->sdk->source(), revision),
              "Could not update the book viewport.");
      if (anchor)
        model_->pendingReveal = currentRevision(*anchor);
      require(app.tree().setVisible(pane_.image.node(), static_cast<bool>(model_->comic) && model_->preference.images),
              "Could not update page visibility.");
      require(app.tree().setVisible(pane_.text.node(), !model_->comic || !model_->preference.images),
              "Could not update text visibility.");
    }
    model_->dirty = false;

    if (model_->pendingSearchJump && model_->searchMatch) {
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
      if (const auto target =
            require(selectedMixedDocumentLink(app.tree(), pane_.text.node()), "Could not inspect the selected link.")) {
        model_->remember();
        model_->pendingReveal = *target;
      }
    }
    if (model_->pendingReveal && !model_->comic) {
      require(revealMixedDocument(managed_, pane_.text.node(), currentRevision(*model_->pendingReveal)),
              "Could not reveal the document anchor.");
      model_->pendingReveal.reset();
    }
    if (model_->pendingRows && !model_->comic) {
      require(scrollMixedDocument(managed_, pane_.text.node(), model_->pendingRows), "Could not scroll the document.");
      model_->pendingRows = 0;
    }
    if (model_->pageChanged) {
      require(setImageViewportSource(managed_, pane_.image.node(), model_->pageSource),
              "Could not bind the page viewport.");
      require(setImageViewportMode(managed_, pane_.image.node(), pageMode(model_->comicView.fit)),
              "Could not restore page fitting.");
      require(setImageViewportZoom(managed_, pane_.image.node(), model_->comicView.zoomPercent),
              "Could not restore page zoom.");
      require(setImageViewportPan(managed_, pane_.image.node(), {model_->comicView.offsetX, model_->comicView.offsetY}),
              "Could not restore page pan.");
      model_->pageChanged = model_->settingsChanged = model_->resetPagePan = false;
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

    const auto textStatus = model_->notice.empty() ? status() : model_->notice;
    if (textStatus != status_) {
      const auto changed = pane_.status.text().set(textStatus);
      require(changed.result(), "Could not update reading status.");
      status_ = textStatus;
    }
  }

  std::string status() const {
    if (model_->comic)
      return std::format("page {}/{} | {} {}% | {}", model_->comicPage + 1, model_->comic->pages().size(),
                         model_->comicView.fit == PageFit::PAGE    ? "fit-page"
                         : model_->comicView.fit == PageFit::WIDTH ? "fit-width"
                                                                   : "actual",
                         model_->comicView.zoomPercent,
                         !model_->preference.images                    ? "images hidden"
                         : model_->comic->format() == BookFormat::PDF  ? "PDF"
                         : model_->comic->format() == BookFormat::DJVU ? "DjVu"
                                                                       : "comic");
    const auto position = model_->bookmark();
    const auto block = model_->document->blocks.empty() ? 0 : position.anchor.block + 1;
    if (position.textByteOffset) {
      return std::format("block {}/{} | byte {} | {} | reading", block, model_->document->blocks.size(),
                         *position.textByteOffset, alignmentName(model_->preference.alignment));
    }
    return std::format("block {}/{} | image {:.1f}% | {} | reading", block, model_->document->blocks.size(),
                       position.anchor.fraction * 100, alignmentName(model_->preference.alignment));
  }

  void synchronize(Application &app) {
    if (generation_ != model_->bookGeneration)
      return;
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
      const bool hostPageIntent =
        model_->pageChanged || model_->settingsChanged || model_->pendingPan.x || model_->pendingPan.y;
      const bool committedCurrent = state.committed &&
                                    state.committedResource == std::optional(model_->pageSource->resource()) &&
                                    state.committedRevision == 1 && !state.preparing && !state.error;
      model_->comicReady = committedCurrent && !hostPageIntent && !model_->pendingComicFraction;

      if (committedCurrent && !hostPageIntent) {
        const auto &placement = *state.committed;
        const auto maximum = std::max<std::int64_t>(0, placement.scaledExtent.height - placement.crop.height);
        bool restoring{};

        if (model_->pendingComicFraction) {
          const auto y =
            static_cast<std::int64_t>(std::llround(*model_->pendingComicFraction * static_cast<double>(maximum)));

          if (y != placement.pan.y) {
            require(setImageViewportPan(managed_, pane_.image.node(), {placement.pan.x, y}),
                    "Could not restore page progress.");
            // Retain the requested fraction until its own geometry commits. Saving an
            // unrelated old placement here would replace the user's intended position.
            restoring = true;
          } else {
            model_->pendingComicFraction.reset();
          }
        }

        model_->comicReady = !restoring;

        if (!restoring) {
          const auto x = static_cast<int>(std::min<std::int64_t>(placement.pan.x, std::numeric_limits<int>::max()));
          const auto y = static_cast<int>(std::min<std::int64_t>(placement.pan.y, std::numeric_limits<int>::max()));
          const auto fraction = maximum ? static_cast<double>(placement.pan.y) / maximum : 0;

          if (model_->comicView.offsetX != x || model_->comicView.offsetY != y || model_->comicFraction != fraction) {
            model_->comicView.offsetX = x;
            model_->comicView.offsetY = y;
            model_->comicFraction = fraction;
            model_->unsaved = true;
          }

          model_->comicPlacement = state.committed;
        }
      }
      if (state.error && state.error != lastPageError_) {
        model_->notice = std::format("Page preparation failed ({}).", static_cast<int>(*state.error));
      }
      lastPageError_ = state.error;
    }
  }

  ManagedScene &managed_;
  ReaderPane pane_;
  std::shared_ptr<ReadingModel> model_;
  std::shared_ptr<ReaderChrome> chrome_;
  std::shared_ptr<BookSearch> search_;
  std::function<void()> synchronizeCommands_;
  std::function<void()> checkpoint_;
  std::optional<SourceError> lastDocumentError_, lastPageError_;
  CellRect readingBounds_;
  std::uint64_t generation_{};
  double wheel_{};
  std::string status_;
};
} // namespace

namespace {
bool reopenForGeometryChange(const ManagedError &error) {
  const auto *runner = std::get_if<ApplicationError>(&error.cause);
  if (error.phase != ManagedPhase::RUN || error.cleanup || !runner || runner->restoration ||
      (error.application && error.application->restoration)) {
    return false;
  }

  const auto *terminal = std::get_if<TerminalError>(&runner->cause);

  return terminal && terminal->kind == TerminalErrorKind::INPUT_PROTOCOL &&
         terminal->protocol_issue == TerminalProtocolIssue::RASTER_GEOMETRY_CHANGED;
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

  return std::format("Reader session failed (managed phase {}, {}).", static_cast<int>(error.phase), detail);
}

bool runReaderSession(const ReaderOptions &options, const std::shared_ptr<ReadingModel> &model, BackgroundPool &pool,
                      const std::shared_ptr<RasterContext> &resources, const std::shared_ptr<SourceBudget> &budget) {
  if (!model->comic && model->currentText && !model->pendingReveal)
    model->pendingReveal = model->currentText;
  model->searchMatch = {};
  model->pendingSearchJump = false;
  auto native = openPortalsTerminal(options, *resources, budget, pool);
  auto &terminal = native.terminal;
  auto chrome = std::make_shared<ReaderChrome>(model);
  auto search = std::make_shared<BookSearch>(model, chrome);

  ReaderPane pane = chrome->pane;
  ui::Ref<LineEdit> path;
  Application *application{};
  ui::ActionSet actions;

  auto refresh = [&] {
    if (application) {
      if (auto result = application->tree().invalidate(pane.node(), Invalidation::PAINT); !result) {
        throw ReaderError(ErrorCode::IO_ERROR, "Could not invalidate Reader view.");
      }
    }
  };

  auto focusPane = [&] {
    ReadingModel::require(application->tree().setVisible(pane.text.node(), !model->comic || !model->preference.images),
                          "Could not activate the text viewport.");
    ReadingModel::require(
      application->tree().setVisible(pane.image.node(), static_cast<bool>(model->comic) && model->preference.images),
      "Could not activate the page viewport.");
    chrome->read(*application);

    if (auto result = model->fullPageContents() ? chrome->contentsPane.focus() : pane.focus(); !result) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not focus reading pane.");
    }
  };

  auto openPath = [&](std::string_view submitted) {
    try {
      model->open(textPath(submitted));
      search->resetBook();
      focusPane();
    } catch (const ReaderError &error) {
      model->notice = error.what();
    }

    refresh();
  };

  chrome->openBook = [&](const std::filesystem::path &book) {
    const auto bytes = book.u8string();

    openPath(std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
  };

  const auto commandCaption = [](std::string_view caption) {
    // The small English command catalog uses ASCII, so bytes equal cell columns.
    std::string padded(caption);

    padded.resize(std::max(padded.size(), COMMAND_CAPTION_COLUMNS), ' ');

    return padded;
  };

  auto open =
    actions.action("open", ui::Action{{.caption = commandCaption("Open book"), .shortcut = "Ctrl+O"}, [&] {
                                        chrome->read(*application);

                                        if (!path.focus()) {
                                          throw ReaderError(ErrorCode::IO_ERROR, "Could not focus book path.");
                                        }
                                      }});

  auto toggleCommands = [&] {
    chrome->toggle(*application);
    refresh();
  };

  auto commands = actions.action("commands", ui::Action{{.caption = "Commands", .shortcut = "F2"}, toggleCommands});
  auto read =
    actions.action("read", ui::Action{{.caption = commandCaption("Read book"), .shortcut = "F2"}, toggleCommands});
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

  auto images =
    actions.action("images", ui::Action{{.caption = commandCaption("Images on/off"), .shortcut = "F7"}, [&] {
                                          model->toggleImages();
                                          focusPane();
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

  auto previousPage = actions.action(
    "previous-page", ui::Action{{.caption = commandCaption("Previous page"), .shortcut = "PgUp"}, [&] {
                                  if (model->comic && !model->fullPageContents()) {
                                    model->comicPageBy(-1);
                                    focusPane();
                                    refresh();

                                    return;
                                  }
                                  move(-static_cast<long long>(std::max<std::size_t>(
                                    1, model->pageRows > PAGE_OVERLAP ? model->pageRows - PAGE_OVERLAP : 1)));
                                }});

  auto nextPage = actions.action(
    "next-page", ui::Action{{.caption = commandCaption("Next page"), .shortcut = "PgDn"}, [&] {
                              if (model->comic && !model->fullPageContents()) {
                                model->comicPageBy(1);
                                focusPane();
                                refresh();

                                return;
                              }
                              move(static_cast<long long>(std::max<std::size_t>(
                                1, model->pageRows > PAGE_OVERLAP ? model->pageRows - PAGE_OVERLAP : 1)));
                            }});

  auto beginning =
    actions.action("beginning", ui::Action{{.caption = commandCaption("Beginning"), .shortcut = "Home"}, [&] {
                                             model->edge(false);
                                             focusPane();
                                             refresh();
                                           }});

  auto ending = actions.action("ending", ui::Action{{.caption = commandCaption("End"), .shortcut = "End"}, [&] {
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

  auto find =
    actions.action("find", ui::Action{{.caption = commandCaption("Find text"), .shortcut = "Ctrl+F"}, [search] {
                                        search->show();
                                      }});

  auto findNext =
    actions.action("find-next", ui::Action{{.caption = commandCaption("Next match"), .shortcut = "F3"}, [search] {
                                             search->navigate(false);
                                           }});

  auto findPrevious = actions.action(
    "find-previous", ui::Action{{.caption = commandCaption("Previous match"), .shortcut = "Shift+F3"}, [search] {
                                  search->navigate(true);
                                }});

  chrome->menuActions = {read,     open,      recent,       contents, find,   findNext, findPrevious, align,
                         images,   nextLink,  previousLink, follow,   back,   up,       down,         previousPage,
                         nextPage, beginning, ending,       fit,      zoomIn, zoomOut,  quit};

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

    const bool comic = static_cast<bool>(model->comic);

    update(recent, model->recentAvailable());
    update(contents, model->contentsCount() != 0);
    update(align, model->hasText);
    update(images, model->hasIllustrations);
    update(nextLink, model->hasInternalLinks);
    update(previousLink, model->hasInternalLinks);
    update(follow, model->hasInternalLinks || model->contents, !model->selectedLink.empty() || model->contents);
    update(back, true, !model->history.empty() || model->fullPageContents());
    update(fit, comic);
    update(zoomIn, comic);
    update(zoomOut, comic);
    update(find, model->hasText);
    update(findNext, model->hasText);
    update(findPrevious, model->hasText);
  };

  auto scene = ui::scene([&](ManagedScene &managedScene, Application &app) {
    application = &app;
    search->attach(managedScene, app);

    // clang-format off
    return ui::vbox(
      ui::hbox(ui::label("Path ").fitWidth(), ui::lineEdit(path, model->pathDraft).flexX(1),
               ui::button(commands).fitWidth()),
      ui::findBar(search->bar, search->source(), BookSearchProjection{}, "", search->configuration()).visible(false),
      ui::hbox(
        ui::vbox(chrome->commandContainer,
          ui::scrollArea(chrome->commandScroll,
            ui::menu(chrome->menu, chrome->menuActions).flexX(1),
            {.horizontal = ScrollBarPolicy::NEVER, .vertical = ScrollBarPolicy::AUTO, .focusable = false})
            .flexX(1).flexY(1).framed("rounded", "Commands / Tab focus"))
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
          }).flexX(1).flexY(1).framed(chrome->contentsFrame, "rounded", "Contents / F2 commands").visible(false),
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
          }).flexX(1).flexY(1).framed(chrome->recentFrame, "rounded", "Recent books / F2 commands / Esc back").visible(false),
        ui::vbox(pane.body,
          ui::overlay(
            ui::mixedDocument(pane.text, model->sdk->source(), model->sdk->revision(), DOCUMENT_VIEW)
              .maxWidth(documentViewportColumns(model->preference.columns)).flexX(1).flexY(1).visible(!model->comic || !model->preference.images),
            ui::imageViewport(pane.image, model->pageSource).flexX(1).flexY(1)
              .visible(static_cast<bool>(model->comic) && model->preference.images))
              .horizontalAlign(LayoutAlign::CENTER).flexX(1).flexY(1),
          ui::label(pane.status, "Loading...").classes("reader-status")
            .framed(FrameOptions{.sides = {.top = true, .right = false, .bottom = false, .left = false}})
            .height(2).flexX(1))
          .flexX(1).flexY(1).framed(chrome->readingFrame, "rounded"))
        .flexX(1).flexY(1)).flexX(1).flexY(1);
    // clang-format on
  });

  scene | ui::theme(nordTheme()) | ui::style("Label.reader-status { foreground: #d8dee9; background: #434c5e; }") |
    ui::onKey(key::F10, quit) | ui::onKey("Ctrl+Q", quit) | ui::onKey("Ctrl+C", quit) | ui::onKey(key::F8, fit) |
    ui::onKey("Ctrl+Up", zoomIn) | ui::onKey("Ctrl+Down", zoomOut) | ui::onKey(key::F9, recent) |
    ui::onKey(key::F2, commands) | ui::onKey(key::F4, contents) | ui::onKey(key::F5, align) |
    ui::onKey(key::F7, images) | ui::onKey("Alt+Left", back) | ui::onKey("Ctrl+F", find) |
    ui::onKey(key::F3, findNext) | ui::onKey("Shift+F3", findPrevious) | ui::onKey(key::F6, nextLink) |
    ui::onKey("Shift+F6", previousLink) | ui::onKey("Ctrl+O", open) |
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
    throw ReaderError(ErrorCode::IO_ERROR, "Could not prepare Portals scene.");
  }

  auto managed = scene.managed();
  const auto size = terminal->size();

  if (!managed || !application || !size) {
    throw ReaderError(ErrorCode::IO_ERROR, "Portals scene did not publish its application.");
  }

  chrome->layout(*application, *size);
  search->resume();
  switch (model->resumeFocus) {
  case ReadingModel::ResumeFocus::PATH:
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
    if (!model->resumeSearch)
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
    model->pathDraft = path.text().get().value_or(pathText(model->document->source));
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
  };
  ReaderScene prepared(managed->get(), pane, model, chrome, search, synchronizeCommands, native.cell, checkpoint);
  const auto result = managed->get().run(prepared, *terminal);
  if (!result) {
    if (reopenForGeometryChange(result.error())) {
      return true;
    }

    throw ReaderError(ErrorCode::IO_ERROR, managedFailureText(result.error()));
  }

  return false;
}
} // namespace

int runReader(const ReaderOptions &options) {
  if (options.comicWheelLines < 1 || options.comicWheelLines > MAX_COMIC_WHEEL_LINES) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Comic wheel lines must be between 1 and 20");
  }

  auto pool =
    ReadingModel::require(BackgroundPool::create({.workers = 1, .pending = 2}), "Could not start Reader workers.");
  auto budget = ReadingModel::require(SourceBudget::create({.maxBytes = options.memoryMiB * 1024 * 1024}),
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

  // A changed native grid retires the old scene and terminal before negotiating another owner.
  // Domain book/position state survives, while stale workers retain only their revoked SDK scope.
  while (runReaderSession(options, model, *pool, resources, budget)) {
    model->pageChanged = true;
  }

  pool->requestStop();
  pool->join();
  return 0;
}
} // namespace reader
