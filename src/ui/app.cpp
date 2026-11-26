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
#include <portals/ui_model_find.hpp>
#include <portals/ui_style.hpp>
#include <reader/app.hpp>
#include <reader/comic.hpp>
#include <reader/image.hpp>
#include <reader/page_model.hpp>
#include <reader/page_view.hpp>
#include <reader/paged_book.hpp>
#include <reader/recent.hpp>
#include <reader/terminal.hpp>
#include <type_traits>

namespace reader {
namespace {
using namespace portals;
constexpr int PAGE_OVERLAP = 2;
constexpr int FOOTER_ROWS = 2;
constexpr int TEXT_WHEEL_LINES = 3;
constexpr int MAX_COMIC_PAN_PIXELS = 131072;
constexpr unsigned MAX_CONTENTS_DEPTH = 12;
constexpr std::size_t COMMAND_CAPTION_COLUMNS = 14;
constexpr std::size_t MAX_HISTORY = 128;
constexpr std::size_t MAX_TILE_CACHE = 8 * 1024 * 1024;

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

std::optional<RgbColor> syntaxForeground(CodeToken token) {
  switch (token) {
  case CodeToken::NONE:
    return {};
  case CodeToken::KEYWORD:
  case CodeToken::PREPROCESSOR:
    return RgbColor{180, 142, 173};
  case CodeToken::TYPE:
  case CodeToken::TAG:
    return RgbColor{129, 161, 193};
  case CodeToken::FUNCTION:
  case CodeToken::ATTRIBUTE:
  case CodeToken::DIFF_HEADER:
    return RgbColor{136, 192, 208};
  case CodeToken::STRING:
  case CodeToken::DIFF_ADDED:
    return RgbColor{163, 190, 140};
  case CodeToken::NUMBER:
    return RgbColor{208, 135, 112};
  case CodeToken::COMMENT:
    return RgbColor{146, 156, 175};
  case CodeToken::VARIABLE:
    return RgbColor{235, 203, 139};
  case CodeToken::PROMPT:
    return RgbColor{143, 188, 187};
  case CodeToken::ERROR:
  case CodeToken::DIFF_REMOVED:
    return RgbColor{191, 97, 106};
  case CodeToken::TEXT:
  case CodeToken::OPERATOR:
  case CodeToken::PUNCTUATION:
  case CodeToken::OUTPUT:
    return RgbColor{216, 222, 233};
  }

  return {};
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

// The UI owner retains all document/layout state; widget hooks only consume prepared values.
class ReadingModel {
public:
  explicit ReadingModel(const ReaderOptions &options) : options_(options) {
    if (options.state) {
      store_.emplace(options.stateDirectory);
      recentStore_.emplace(options.stateDirectory);
    }

    open(options.book);
  }

  void open(const std::filesystem::path &path) {
    std::shared_ptr<const PageSource> nextComic;
    std::shared_ptr<Document> next;
    if (isPagedPath(path)) {
      ComicLimits comicLimits;
      comicLimits.maxPageBytes = options_.pageMiB * 1024 * 1024;
      nextComic = openPagedBook(path, comicLimits, options_.pdf, options_.djvu);
      next = std::make_shared<Document>();
      next->source = nextComic->sourcePath();
      next->title = nextComic->title();
      next->format = nextComic->format();
    } else {
      next = std::make_shared<Document>(loadBook(path, {}, options_.load));
      highlightCode(*next, options_.syntax);
    }

    bool nextText{};
    bool nextIllustrations{};
    bool nextLinks{};

    for (const auto &block : next->blocks) {
      if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
        for (const auto &span : paragraph->spans) {
          nextText = nextText || span.text.find_first_not_of(" \t\r\n") != std::string::npos;
          nextLinks = nextLinks || (!span.link.empty() && next->anchors.contains(span.link));
        }
      } else {
        nextIllustrations = true;
      }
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
    if (nextComic && restored && restored->comicFingerprint != nextComic->fingerprint())
      restored.reset();

    auto nextPage = std::size_t{};

    if (nextComic && restored) {
      const auto entries = nextComic->pages();
      const auto found = std::ranges::find(entries, restored->pageId, &ComicPageInfo::id);

      nextPage = found != entries.end() ? static_cast<std::size_t>(found - entries.begin())
                                        : std::min(restored->anchor.block, entries.size() - 1);
    }
    std::unique_ptr<PageModel> nextPages;
    if (nextComic && application_) {
      nextPages = std::make_unique<PageModel>(application_->tree(), context_, *executor_, nextComic, pageOptions());
      nextPages->request(nextPage);
    }
    // Prepare the replacement before dropping the currently readable book.
    auto nextImages = std::make_unique<ImageStore>(next);

    save();
    pages = std::move(nextPages);
    comic = std::move(nextComic);
    comicPage = nextPage;
    comicScaled = {};
    comicViewport = {};
    comicGeometryReady = false;
    document = std::move(next);
    hasText = nextText;
    hasIllustrations = nextIllustrations || static_cast<bool>(comic);
    hasInternalLinks = nextLinks;
    images = std::move(nextImages);
    preference = restored.value_or(ReadingPosition{});
    if (options_.columns)
      preference.columns = *options_.columns;
    if (options_.alignment)
      preference.alignment = *options_.alignment;
    if (!options_.images)
      preference.images = false;
    comicView = preference.pageView;
    pendingComicFraction = comic ? std::optional(preference.anchor.fraction) : std::nullopt;
    pendingAnchor = preference.anchor;
    layout = {};
    offset = 0;
    contents = false;
    contentsSidebar = false;
    tocIndex = 0;
    history.clear();
    selectedLink.clear();
    searchMatch = {};
    pendingSearchJump = false;
    notice = std::move(warning);
    recentVisible = false;

    if (recentStore_) {
      try {
        recentStore_->remember(document->source, document->title, document->format);
        recentBooks = recentStore_->load();
      } catch (const ReaderError &error) {
        notice = std::string("Recent books: ") + error.what();
      }
    }

    ++bookGeneration;
    dirty = true;
    unsaved = true;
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

  void bindComic(Application &app, Node<Widget> context, BackgroundExecutor &executor) {
    application_ = &app;
    context_ = context;
    executor_ = &executor;
    if (comic) {
      pages = std::make_unique<PageModel>(app.tree(), context, executor, comic, pageOptions());
      pages->request(comicPage);
    }
  }

  void retireComic() noexcept {
    pages.reset();
  }

  std::size_t contentsCount() const {
    return comic ? (comic->outline().empty() ? comic->pages().size() : comic->outline().size())
                 : document->contents.size();
  }

  std::string pageContentsTitle(std::size_t index) const {
    if (!comic->outline().empty()) {
      return comic->outline()[index].title;
    }

    return (comic->format() == BookFormat::PDF || comic->format() == BookFormat::DJVU)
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

    if (contentsCount() == 0) {
      return;
    }

    tocIndex = static_cast<std::size_t>(
      std::clamp<long long>(static_cast<long long>(tocIndex) + amount, 0, static_cast<long long>(contentsCount() - 1)));
  }

  void dismissContents() {
    notice.clear();
    contents = contents && contentsSidebar;
  }

  Anchor comicAnchor() const {
    const auto maximum = std::max(0, comicScaled.height - comicViewport.height);

    return {comicPage, pendingComicFraction.value_or(maximum ? static_cast<double>(comicView.offsetY) / maximum : 0)};
  }

  bool serviceComic() {
    return pages && pages->service();
  }

  int wheelLines() const noexcept {
    return comic && !fullPageContents() ? options_.comicWheelLines : TEXT_WHEEL_LINES;
  }

  void comicPageBy(long long delta) {
    notice.clear();

    if (!comic)
      return;

    const auto next = static_cast<std::size_t>(std::clamp<long long>(
      static_cast<long long>(comicPage) + delta, 0, static_cast<long long>(comic->pages().size() - 1)));

    if (next == comicPage)
      return;
    if (pages)
      pages->request(next);
    comicPage = next;
    comicGeometryReady = false;
    comicView.offsetX = comicView.offsetY = 0;
    comicScaled = {};
    pendingComicFraction.reset();
    unsaved = true;
  }

  void panComic(int horizontal, int vertical) {
    notice.clear();

    if (!comic || fullPageContents())
      return;

    const auto maximumX = std::max(0, comicScaled.width - comicViewport.width);
    const auto maximumY = std::max(0, comicScaled.height - comicViewport.height);

    comicView.offsetX =
      static_cast<int>(std::clamp<long long>(static_cast<long long>(comicView.offsetX) + horizontal, 0, maximumX));
    comicView.offsetY =
      static_cast<int>(std::clamp<long long>(static_cast<long long>(comicView.offsetY) + vertical, 0, maximumY));
    pendingComicFraction.reset();
    unsaved = true;
  }

  void zoomComic(int direction) {
    if (!comic) {
      return;
    }

    notice.clear();

    const auto previous = comicView.zoomPercent;

    comicView.zoomPercent = std::clamp(previous + direction * 25, 25, 800);

    const auto ratio = static_cast<double>(comicView.zoomPercent) / previous;

    comicView.offsetX =
      std::max(0, static_cast<int>(
                    std::lround((comicView.offsetX + comicViewport.width / 2.0) * ratio - comicViewport.width / 2.0)));
    comicView.offsetY =
      std::max(0, static_cast<int>(std::lround((comicView.offsetY + comicViewport.height / 2.0) * ratio -
                                               comicViewport.height / 2.0)));
    comicGeometryReady = false;
    pendingComicFraction.reset();
    unsaved = true;
  }

  void fitComic() {
    if (!comic) {
      return;
    }

    notice.clear();
    comicView.fit = comicView.fit == PageFit::PAGE ? PageFit::WIDTH : PageFit::PAGE;
    comicView.zoomPercent = 100;
    comicView.offsetX = comicView.offsetY = 0;
    comicGeometryReady = false;
    pendingComicFraction.reset();
    unsaved = true;
  }

  void ensureLayout(int columns, PixelSize cell, WidthPolicy policy) {
    columns = std::max(1, std::min(columns, preference.columns));
    if (!dirty && layout.options.columns == columns && layout.options.cell == cell &&
        layout.options.widthPolicy == policy) {
      applySearchJump();

      return;
    }
    const auto anchor = pendingAnchor.value_or(layout.anchor(offset));

    LayoutOptions settings{.columns = columns, .cell = cell, .alignment = preference.alignment, .widthPolicy = policy};

    auto next = buildLayout(*document, settings, [&](std::string_view key) {
      if (!preference.images)
        return PixelSize{1, 1};
      try {
        return images->size(key);
      } catch (const ReaderError &) {
        return PixelSize{1, 1};
      }
    });

    offset = next.restore(anchor);
    layout = std::move(next);
    pendingAnchor.reset();
    dirty = false;

    if (searchMatch) {
      pendingSearchJump = true;
    }

    applySearchJump();
    clamp();
  }

  void applySearchJump() {
    if (!pendingSearchJump || !searchMatch) {
      return;
    }

    offset = layout.rowForTextRange(searchMatch.rowId().value - 1, searchMatch.begin(), searchMatch.end());
    pendingSearchJump = false;
    clamp();
    unsaved = true;
  }

  void clamp() {
    const auto last = layout.rows.size() > pageRows ? layout.rows.size() - pageRows : 0;

    offset = std::min(offset, last);
  }

  void move(long long amount) {
    notice.clear();

    if (fullPageContents()) {
      moveContents(amount);
    } else if (comic) {
      if (amount == 0) {
        return;
      }

      if (!preference.images) {
        comicPageBy(amount > 0 ? 1 : -1);

        return;
      }

      // An unprepared/loading page has no measured scroll range. It must not
      // look like a fully visible page to queued wheel or key-repeat events.
      if (!comicGeometryReady || !pages || pages->state() != PageLoadState::READY || pages->pageIndex() != comicPage ||
          comicScaled.width <= 0 || comicScaled.height <= 0 || comicViewport.width <= 0 || comicViewport.height <= 0) {
        return;
      }

      const auto maximum = std::max(0, comicScaled.height - comicViewport.height);

      if (maximum > 0) {
        const auto before = comicView.offsetY;
        const auto rowPixels = std::max(1, comicCell.height);
        const auto rows =
          std::clamp<long long>(amount, -MAX_COMIC_PAN_PIXELS / rowPixels, MAX_COMIC_PAN_PIXELS / rowPixels);

        panComic(0, static_cast<int>(rows * rowPixels));

        if (before != comicView.offsetY) {
          return;
        }
      }

      const auto previous = comicPage;

      comicPageBy(amount > 0 ? 1 : -1);

      if (comicPage != previous && amount < 0) {
        // Apply the bottom anchor only after the previous page's own geometry
        // is ready; it may have a different aspect ratio or decoded size.
        pendingComicFraction = 1.0;
      }
    } else {
      const auto next =
        std::clamp<long long>(static_cast<long long>(offset) + amount, 0, static_cast<long long>(layout.rows.size()));

      offset = static_cast<std::size_t>(next);
      clamp();
      selectedLink.clear();
      unsaved = true;
    }
  }

  void edge(bool end) {
    notice.clear();

    if (fullPageContents())
      tocIndex = end && contentsCount() != 0 ? contentsCount() - 1 : 0;
    else if (comic) {
      comicPageBy(end ? static_cast<long long>(comic->pages().size()) : -static_cast<long long>(comic->pages().size()));
    } else {
      offset = end ? layout.rows.size() : 0;
      clamp();
      selectedLink.clear();
      unsaved = true;
    }
  }

  void jump(std::string_view target) {
    const auto found = document->anchors.find(std::string(target));

    if (found == document->anchors.end()) {
      notice = "This internal target is unavailable.";

      return;
    }
    if (history.size() == MAX_HISTORY)
      history.erase(history.begin());
    history.push_back(layout.anchor(offset));
    contents = contents && contentsSidebar;
    offset = layout.restore({found->second, 0});
    clamp();
    selectedLink.clear();
    notice.clear();
    unsaved = true;
  }

  void back() {
    notice.clear();

    if (fullPageContents()) {
      contents = false;

      return;
    }
    if (history.empty()) {
      return;
    }
    if (comic) {
      const auto target = history.back();

      history.pop_back();
      comicPageBy(static_cast<long long>(target.block) - static_cast<long long>(comicPage));
      pendingComicFraction = target.fraction;
      comicGeometryReady = false;
      contents = contents && contentsSidebar;

      return;
    }
    offset = layout.restore(history.back());
    history.pop_back();
    clamp();
    selectedLink.clear();
    unsaved = true;
  }

  void activateContents() {
    notice.clear();

    if (tocIndex >= contentsCount()) {
      return;
    }

    if (comic) {
      if (history.size() == MAX_HISTORY) {
        history.erase(history.begin());
      }

      history.push_back(comicAnchor());
      comicPageBy(static_cast<long long>(contentsPage(tocIndex)) - static_cast<long long>(comicPage));
      contents = contents && contentsSidebar;

      return;
    }

    jump(document->contents[tocIndex].target);
  }

  void activate() {
    notice.clear();

    if (fullPageContents()) {
      activateContents();
    } else if (!selectedLink.empty()) {
      jump(selectedLink);
    }
  }

  void cycleAlignment() {
    if (!hasText) {
      return;
    }

    notice.clear();
    preference.alignment = static_cast<Alignment>((static_cast<int>(preference.alignment) + 1) % 4);
    dirty = unsaved = true;
  }

  void toggleImages() {
    if (!hasIllustrations) {
      return;
    }

    notice.clear();
    preference.images = !preference.images;
    dirty = unsaved = true;
  }

  void save() {
    if (!document || !options_.state || !unsaved)
      return;

    auto value = preference;

    if (comic) {
      value.anchor = comicAnchor();
      value.pageId = comic->pages()[comicPage].id;
      value.comicFingerprint = comic->fingerprint();
      value.pageView = comicView;
    } else {
      value.anchor = pendingAnchor.value_or(layout.anchor(offset));
      value.pageId.clear();
      value.comicFingerprint = 0;
      value.pageView = {};
    }
    try {
      positionStoreFor(*document).save(document->source, value);
      unsaved = false;
    } catch (const ReaderError &error) {
      notice = std::string("Position not saved: ") + error.what();
    }
  }

  std::shared_ptr<const PageSource> comic;
  std::unique_ptr<PageModel> pages;
  std::size_t comicPage{};
  PageViewSettings comicView;
  PixelSize comicScaled{}, comicViewport{}, comicCell{1, 1};
  bool comicGeometryReady{};
  std::optional<double> pendingComicFraction;
  std::shared_ptr<const Document> document;
  std::unique_ptr<ImageStore> images;
  ReadingPosition preference;
  Layout layout;
  std::size_t offset{}, pageRows{1}, tocIndex{};
  std::uint64_t bookGeneration{}, presentation{};
  CellSize terminalSize;
  bool contents{}, contentsSidebar{}, dirty{true}, unsaved{};
  bool hasText{}, hasIllustrations{}, hasInternalLinks{};
  bool recentVisible{};
  std::size_t recentIndex{};
  std::vector<RecentBook> recentBooks;
  std::optional<Anchor> pendingAnchor;
  std::vector<Anchor> history;
  std::string selectedLink, notice;
  FindMatch searchMatch;
  bool pendingSearchJump{};

private:
  PositionStore positionStoreFor(const Document &book) const {
    auto directory = store_->directory();

    if (book.format == BookFormat::HTML) {
      directory /= "html-v1-" + std::to_string(static_cast<unsigned>(options_.load.textEncoding));
    } else if (book.format == BookFormat::MARKDOWN) {
      directory /= "markdown-v1-" + std::to_string(static_cast<unsigned>(options_.load.textEncoding));
    } else if (book.format == BookFormat::TEXT) {
      // Block identities depend on decoding and paragraph policy. Keep their
      // bookmarks separate instead of restoring an incompatible source layout.
      directory /= std::format("text-v1-{}-{}", static_cast<unsigned>(options_.load.textEncoding),
                               static_cast<unsigned>(options_.load.textMode));
    }

    return PositionStore(std::move(directory));
  }

  PageModelOptions pageOptions() const {
    PageModelOptions settings;
    settings.maxDecodedBytes = options_.pageCacheMiB * 1024 * 1024;
    settings.imageLimits.maxImageBytes = options_.pageMiB * 1024 * 1024;

    return settings;
  }

  Application *application_{};
  Node<Widget> context_;
  BackgroundExecutor *executor_{};
  ReaderOptions options_;
  std::optional<PositionStore> store_;
  std::optional<RecentStore> recentStore_;
};

struct PaintRun {
  CellPoint origin;
  GraphemeText text;
  CellStyle style;
};

struct LinkHit {
  CellRect area;
  std::string target;
};

class ReaderPane final : public SizedWidget {
public:
  explicit ReaderPane(std::shared_ptr<ReadingModel> model)
      : SizedWidget(DEFAULT_VIEWPORT_POLICY), model_(std::move(model)) {
  }

  std::expected<CellSize, TreeError> measure(CellSize available) override {
    return available.normalized();
  }

  std::expected<void, TreeError> arrange(CellRect area) override {
    bounds_ = rect({}, area.size());

    return {};
  }

  void prepare(const NodeGeometry &geometry, PixelSize cell, WidthPolicy policy) {
    model_->comicGeometryReady = false;
    runs_.clear();
    fills_.clear();
    links_.clear();
    readingClip_ = {};
    raster_ = std::make_shared<RasterFrame>();
    background_ = computedStyle() ? computedStyle()->normal : paperStyle();
    raster_->background = background_;
    raster_->revision = ++revision_;
    raster_->viewport = model_->terminalSize;
    geometry_ = geometry;
    policy_ = policy;

    const auto visible = geometry.surface.intersection(geometry.clip);
    const auto size = visible.size();

    if (!geometry.valid || visible.empty())
      return;

    const auto origin = visible.origin();

    const CellPoint localOrigin{origin.x - geometry.surface.origin().x, origin.y - geometry.surface.origin().y};
    contentTop_ = localOrigin.y + 1;
    if (size.width < 2 || size.height < 1 + FOOTER_ROWS + 1) {
      addText(localOrigin, model_->presentation % 2 ? ">" : ":", background_, 1);

      if (size.height > FOOTER_ROWS) {
        prepareFooter(localOrigin, size, model_->notice);
      }

      return;
    }
    // A wide grapheme needs two cells even when the usual side padding cannot fit.
    const int width = std::max(2, size.width - 2);
    const int height = std::max(0, size.height - 1 - FOOTER_ROWS);

    readingClip_ = rect({origin.x, origin.y + 1}, {size.width, height});
    model_->pageRows = static_cast<std::size_t>(std::max(1, height));
    if (model_->comic) {
      const int comicWidth = size.width - 2;
      if (comicWidth <= 0) {
        addText(localOrigin, model_->presentation % 2 ? ">" : ":", background_, 1);

        return;
      }
      model_->comicCell = cell;
      model_->layout.options.columns = comicWidth;
      if (model_->fullPageContents())
        prepareComicContents(localOrigin.x + 1, height, comicWidth);
      else
        prepareComic(localOrigin.x + 1, height, comicWidth, cell);
      addText(localOrigin, model_->presentation % 2 ? ">" : ":", background_, 1);

      const auto mode = model_->fullPageContents()                     ? "contents"
                        : model_->document->format == BookFormat::DJVU ? "DjVu"
                        : model_->document->format == BookFormat::PDF  ? "PDF"
                                                                       : "comic";
      const auto footer = model_->notice.empty() ? std::format("page {}/{} | {} {}% | {}", model_->comicPage + 1,
                                                               model_->comic->pages().size(),
                                                               model_->comicView.fit == PageFit::PAGE    ? "fit-page"
                                                               : model_->comicView.fit == PageFit::WIDTH ? "fit-width"
                                                                                                         : "actual",
                                                               model_->comicView.zoomPercent, mode)
                                                 : model_->notice;

      prepareFooter(localOrigin, size, footer);

      return;
    }
    model_->ensureLayout(width, cell, policy);
    model_->clamp();
    const int left = localOrigin.x + std::max(0, (size.width - model_->layout.options.columns) / 2);
    if (model_->fullPageContents())
      prepareContents(left, height);
    else
      prepareBook(left, height, cell);

    const auto footer =
      model_->notice.empty()
        ? std::format("row {}/{} | {} | {}", model_->offset + 1, model_->layout.rows.size(),
                      alignmentName(model_->preference.alignment), model_->fullPageContents() ? "contents" : "reading")
        : model_->notice;
    // A reserved visible cell changes once per prepared frame, including image-only scrolls.
    // FrameWriter skips empty cell diffs, so raster delivery must not depend on status text.
    addText(localOrigin, model_->presentation % 2 ? ">" : ":", background_, 1);
    prepareFooter(localOrigin, size, footer);
  }

  std::expected<void, TreeError> paint(PaintContext &context) override {
    const RenderCommand fill = FillCommand{bounds_, bounds_, background_};
    if (auto result = context.submit(std::span(&fill, 1)); !result)
      return result;
    for (const auto &[area, style] : fills_) {
      const RenderCommand stripe = FillCommand{area, bounds_, style};

      if (auto result = context.submit(std::span(&stripe, 1)); !result) {
        return result;
      }
    }

    for (const auto &run : runs_) {
      const RenderCommand text = TextCommand{run.origin, run.text, bounds_, run.style};
      if (auto result = context.submit(std::span(&text, 1)); !result)
        return result;
    }

    return {};
  }

  std::shared_ptr<const RasterFrame> raster() const {
    return raster_;
  }

  void cycleLink(bool reverse) {
    std::vector<std::string> targets;
    for (const auto &link : links_)
      if (std::find(targets.begin(), targets.end(), link.target) == targets.end())
        targets.push_back(link.target);

    model_->notice.clear();

    if (targets.empty()) {
      model_->selectedLink.clear();

      return;
    }
    const auto found = std::find(targets.begin(), targets.end(), model_->selectedLink);
    std::size_t index =
      found == targets.end() ? (reverse ? 0 : targets.size() - 1) : static_cast<std::size_t>(found - targets.begin());
    index = reverse ? (index + targets.size() - 1) % targets.size() : (index + 1) % targets.size();
    model_->selectedLink = targets[index];
    model_->notice.clear();
  }

  bool event(const RoutedEvent &event) {
    if (const auto *action = std::get_if<ActionEvent>(&event)) {
      if (action->keyAction == KeyAction::RELEASE)
        return false;
      switch (action->action) {
      case Action::MOVE_UP:
        model_->move(-1);

        return true;
      case Action::MOVE_DOWN:
        model_->move(1);

        return true;
      case Action::MOVE_HOME:
        model_->edge(false);

        return true;
      case Action::MOVE_END:
        model_->edge(true);

        return true;
      case Action::CANCEL:
        if (model_->contents) {
          model_->dismissContents();

          return true;
        }

        return false;
      case Action::ACTIVATE:
        model_->activate();

        return true;
      case Action::MOVE_LEFT:
        if (model_->comic && !action->modifiers.alt && !model_->fullPageContents()) {
          if (model_->comicScaled.width > model_->comicViewport.width)
            model_->panComic(-model_->comicCell.width, 0);
          else
            model_->comicPageBy(-1);

          return true;
        }
        if (action->modifiers.alt) {
          model_->back();

          return true;
        }

        return false;
      case Action::MOVE_RIGHT:
        if (model_->comic && !model_->fullPageContents()) {
          if (model_->comicScaled.width > model_->comicViewport.width)
            model_->panComic(model_->comicCell.width, 0);
          else
            model_->comicPageBy(1);

          return true;
        }

        return false;
      default:
        return false;
      }
    }
    if (const auto *key = std::get_if<KeyEvent>(&event)) {
      if (key->action == KeyAction::RELEASE)
        return false;

      const auto page = static_cast<long long>(
        std::max<std::size_t>(1, model_->pageRows > PAGE_OVERLAP ? model_->pageRows - PAGE_OVERLAP : 1));

      if (key->key == InputKey::PAGE_DOWN) {
        if (model_->comic && !model_->fullPageContents())
          model_->comicPageBy(1);
        else
          model_->move(page);

        return true;
      }
      if (key->key == InputKey::PAGE_UP) {
        if (model_->comic && !model_->fullPageContents())
          model_->comicPageBy(-1);
        else
          model_->move(-page);

        return true;
      }
      if (key->key == InputKey::LEFT && key->modifiers.alt) {
        model_->back();

        return true;
      }
    }
    if (const auto *text = std::get_if<TextInputEvent>(&event)) {
      if (model_->comic && !text->modifiers.alt && !text->modifiers.control &&
          (text->scalar == U'+' || text->scalar == U'=' || text->scalar == U'-')) {
        model_->zoomComic(text->scalar == U'-' ? -1 : 1);

        return true;
      }
      if (text->scalar == U' ' && !text->modifiers.alt && !text->modifiers.control) {
        model_->move(static_cast<long long>(
          std::max<std::size_t>(1, model_->pageRows - std::min<std::size_t>(PAGE_OVERLAP, model_->pageRows - 1))));

        return true;
      }
    }
    if (const auto *mouse = std::get_if<MouseInputEvent>(&event)) {
      if (mouse->action == MouseAction::SCROLL &&
          (mouse->button == MouseButton::WHEEL_UP || mouse->button == MouseButton::WHEEL_DOWN)) {
        wheel_ += (mouse->button == MouseButton::WHEEL_UP ? -1 : 1) * mouse->wheelDelta * model_->wheelLines();

        const auto rows = static_cast<long long>(wheel_);

        wheel_ -= static_cast<double>(rows);
        model_->move(rows);

        return true;
      }
      if (mouse->action == MouseAction::PRESS && mouse->button == MouseButton::LEFT) {
        const CellPoint local{mouse->column - geometry_.surface.origin().x, mouse->row - geometry_.surface.origin().y};
        if (model_->fullPageContents() && readingClip_.contains({mouse->column, mouse->row})) {
          const auto first = model_->tocIndex / model_->pageRows * model_->pageRows;
          const auto index = first + static_cast<std::size_t>(std::max(0, local.y - contentTop_));

          if (local.y >= contentTop_ && local.y < contentTop_ + static_cast<int>(model_->pageRows) &&
              index < model_->contentsCount()) {
            model_->tocIndex = index;
            model_->activate();

            return true;
          }
        }
        for (const auto &link : links_)
          if (link.area.contains(local)) {
            model_->jump(link.target);

            return true;
          }
      }
    }

    return false;
  }

private:
  void prepareFooter(CellPoint origin, CellSize size, std::string_view text) {
    auto style = paperStyle();
    auto separator = style;

    style.background = RgbColor{59, 66, 82};
    style.foreground = model_->notice.empty() ? RgbColor{216, 222, 233} : RgbColor{235, 203, 139};
    separator.foreground = RgbColor{76, 86, 106};

    const auto row = origin.y + size.height - 1;

    fills_.push_back({rect({origin.x, row}, {size.width, 1}), style});
    addText({origin.x, row - 1}, std::string(static_cast<std::size_t>(size.width), '-'), separator, size.width);
    addText({origin.x + 1, row}, text, style, size.width - 2);
  }

  void addText(CellPoint point, std::string_view bytes, CellStyle style, int columns) {
    if (columns <= 0 || bytes.empty())
      return;

    auto text = GraphemeText::from(sanitizeText(bytes), policy_);

    if (!text)
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid prepared text.");

    const auto prefix = text->clipPrefix(columns);

    if (prefix.byte_end < text->bytes().size())
      text = GraphemeText::from(text->bytes().substr(0, prefix.byte_end), policy_);
    runs_.push_back({point, std::move(*text), style});
  }

  void prepareContents(int left, int height) {
    const auto &entries = model_->document->contents;

    if (entries.empty()) {
      addText({left, contentTop_}, "No contents available. Esc returns to reading.", background_,
              model_->layout.options.columns);

      return;
    }
    const auto first = model_->tocIndex / model_->pageRows * model_->pageRows;

    for (int y = 0; y < height && first + static_cast<std::size_t>(y) < entries.size(); ++y) {
      const auto index = first + static_cast<std::size_t>(y);
      const auto &entry = entries[index];
      auto style = background_;

      if (index == model_->tocIndex) {
        style = navigationSelectionStyle();
        fills_.push_back({rect({0, y + contentTop_}, {bounds_.size().width, 1}), style});
      }
      const auto indent = std::min<int>(static_cast<int>(std::min(entry.depth, MAX_CONTENTS_DEPTH)) * 2,
                                        model_->layout.options.columns / 2);

      addText({left, y + contentTop_},
              std::string(index == model_->tocIndex ? "> " : "  ") +
                std::string(static_cast<std::size_t>(indent), ' ') + entry.title,
              style, model_->layout.options.columns);
    }
  }

  void prepareComicContents(int left, int height, int width) {
    const auto count = model_->contentsCount();
    const auto first = model_->tocIndex / model_->pageRows * model_->pageRows;

    for (std::size_t index = first; index < count && index - first < static_cast<std::size_t>(height); ++index) {
      auto style = background_;

      if (index == model_->tocIndex) {
        style = navigationSelectionStyle();
        fills_.push_back({rect({0, contentTop_ + static_cast<int>(index - first)}, {bounds_.size().width, 1}), style});
      }
      addText({left, contentTop_ + static_cast<int>(index - first)},
              std::format("{}{}{}", index == model_->tocIndex ? "> " : "  ",
                          std::string(std::min(model_->pageContentsDepth(index), MAX_CONTENTS_DEPTH) * 2, ' '),
                          model_->pageContentsTitle(index)),
              style, width);
    }
  }

  void prepareComic(int left, int height, int width, PixelSize cell) {
    if (!model_->preference.images) {
      addText({left, contentTop_}, "[Page image is hidden; F7 shows it.]", background_, width);

      return;
    }
    if (!model_->pages || model_->pages->state() == PageLoadState::PENDING) {
      addText({left, contentTop_}, "Loading page...", background_, width);

      return;
    }
    if (model_->pages->state() == PageLoadState::FAILED) {
      addText({left, contentTop_}, std::string("Page unavailable: ") + std::string(model_->pages->error()), background_,
              width);

      return;
    }
    auto pixels = model_->pages->image();

    if (!pixels || height <= 0 || cell.width <= 0 || cell.height <= 0)
      return;
    try {
      const PixelSize viewport{width * cell.width, height * cell.height};

      auto geometry = pageViewGeometry(pixels->size, viewport, model_->comicView);

      if (model_->pendingComicFraction) {
        model_->comicView.offsetY = static_cast<int>(
          std::lround(*model_->pendingComicFraction * (geometry.scaled.height - geometry.visible.height)));
        model_->pendingComicFraction.reset();
        geometry = pageViewGeometry(pixels->size, viewport, model_->comicView);
      } else if (model_->comicViewport.width > 0 && model_->comicViewport != viewport) {
        const auto oldMaximum = std::max(0, model_->comicScaled.height - model_->comicViewport.height);

        if (oldMaximum > 0) {
          model_->comicView.offsetY =
            static_cast<int>(std::lround(static_cast<double>(model_->comicView.offsetY) / oldMaximum *
                                         (geometry.scaled.height - geometry.visible.height)));
          geometry = pageViewGeometry(pixels->size, viewport, model_->comicView);
        }
      }
      model_->comicViewport = viewport;
      model_->comicScaled = geometry.scaled;
      model_->comicGeometryReady = true;
      model_->comicView.offsetX = geometry.sourceX;
      model_->comicView.offsetY = geometry.sourceY;

      const auto marginX = geometry.left / cell.width;
      const auto marginY = geometry.top / cell.height;

      constexpr int MAX_TILE_WIDTH = 4096;
      constexpr int TILE_ROWS = 12;

      const auto tileWidth = std::max(cell.width, MAX_TILE_WIDTH / cell.width * cell.width);
      const auto tileHeight = std::max(cell.height, TILE_ROWS * cell.height);

      constexpr std::size_t CELL_FRAME_RESERVE_BYTES = 2 * 1024 * 1024;
      constexpr std::size_t MAX_COMIC_PAYLOAD_BYTES = MixedLimits{}.maxFrameBytes - CELL_FRAME_RESERVE_BYTES;
      std::size_t payloadBytes{};
      for (int y = 0; y < geometry.visible.height; y += tileHeight) {
        for (int x = 0; x < geometry.visible.width; x += tileWidth) {
          if (raster_->images.size() == MixedLimits{}.maxImageTiles)
            throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Comic viewport exceeds the tile count limit");
          const PixelSize crop{std::min(tileWidth, geometry.visible.width - x),
                               std::min(tileHeight, geometry.visible.height - y)};
          const auto key = std::format("comic:{}:{}:{}:{}:{}:{}:{}:{}", model_->bookGeneration, model_->comicPage,
                                       geometry.scaled.width, geometry.scaled.height, geometry.sourceX + x,
                                       geometry.sourceY + y, crop.width, crop.height);

          auto found = tiles_.find(key);
          std::shared_ptr<const std::string> payload;
          if (found != tiles_.end())
            payload = found->second;
          else {
            auto image = scaleCrop(*pixels, geometry.scaled, geometry.sourceX + x, geometry.sourceY + y, crop);

            payload = std::make_shared<const std::string>(encodeSixel(image));
            if (retained_ + payload->size() > MAX_TILE_CACHE) {
              tiles_.clear();
              retained_ = 0;
            }
            if (payload->size() <= MAX_TILE_CACHE) {
              tiles_[key] = payload;
              retained_ += payload->size();
            }
          }
          if (payload->size() > MAX_COMIC_PAYLOAD_BYTES - payloadBytes)
            throw ReaderError(ErrorCode::LIMIT_EXCEEDED,
                              "Comic viewport exceeds its SIXEL byte limit; reduce its size");
          payloadBytes += payload->size();
          const CellPoint absolute{geometry_.surface.origin().x + left + marginX + x / cell.width,
                                   geometry_.surface.origin().y + contentTop_ + marginY + y / cell.height};

          const auto area =
            rect(absolute, {(crop.width + cell.width - 1) / cell.width, (crop.height + cell.height - 1) / cell.height})
              .intersection(readingClip_);

          if (!area.empty())
            raster_->images.push_back(
              {area, payload, rect(area.origin(), {crop.width / cell.width, crop.height / cell.height})});
        }
      }
    } catch (const ReaderError &error) {
      raster_->images.clear();
      addText({left, contentTop_}, std::string("Page viewport: ") + error.what(), background_, width);
    }
  }

  void prepareBook(int left, int height, PixelSize cell) {
    const auto &rows = model_->layout.rows;

    for (int y = 0; y < height && model_->offset + static_cast<std::size_t>(y) < rows.size(); ++y) {
      const auto index = model_->offset + static_cast<std::size_t>(y);

      if (const auto *text = std::get_if<TextRow>(&rows[index])) {
        auto rowStyle = background_;

        const auto &paragraph = std::get<Paragraph>(model_->document->blocks[text->block]);

        if (text->preformatted || !paragraph.syntaxLanguage.empty()) {
          rowStyle.background = RgbColor{59, 66, 82};
          fills_.push_back({rect({left, y + contentTop_}, {model_->layout.options.columns, 1}), rowStyle});
        }

        int x = left + text->leading;
        std::size_t renderedByte{};
        const auto selected = model_->searchMatch && model_->searchMatch.rowId().value == text->block + 1
                                ? renderedMatchRanges(*text, model_->searchMatch.begin(), model_->searchMatch.end())
                                : std::vector<TextByteRange>{};

        for (const auto &span : text->spans) {
          auto style = rowStyle;

          if (span.code) {
            style.foreground = RgbColor{235, 203, 139};
            style.background = RgbColor{59, 66, 82};
          }
          if (const auto color = syntaxForeground(span.token)) {
            style.foreground = *color;
            style.background = RgbColor{59, 66, 82};
          }

          style.bold |= span.bold;
          style.italic |= span.italic;
          style.underline |= span.underline || !span.link.empty();
          if (!span.link.empty())
            style.foreground = RgbColor{136, 192, 208};
          if (!span.link.empty() && span.link == model_->selectedLink) {
            style.background = RgbColor{67, 76, 94};
            style.bold = true;
          }
          const auto paintPart = [&](std::string_view bytes, bool highlighted) {
            if (bytes.empty()) {
              return;
            }

            auto partStyle = style;

            if (highlighted) {
              partStyle.foreground = RgbColor{46, 52, 64};
              partStyle.background = RgbColor{235, 203, 139};
              partStyle.bold = true;
            }

            const auto count = runs_.size();

            addText({x, y + contentTop_}, bytes, partStyle, std::max(0, bounds_.size().width - x));

            const auto cells = runs_.size() == count ? 0 : runs_.back().text.measure();

            if (!span.link.empty() && cells > 0) {
              links_.push_back({rect({x, y + contentTop_}, {cells, 1}), span.link});
            }

            x += cells;
          };

          const auto spanEnd = renderedByte + span.text.size();
          auto partBegin = renderedByte;

          for (const auto &range : selected) {
            const auto begin = std::max(renderedByte, range.begin);
            const auto end = std::min(spanEnd, range.end);

            if (begin >= end) {
              continue;
            }

            paintPart(std::string_view(span.text).substr(partBegin - renderedByte, begin - partBegin), false);
            paintPart(std::string_view(span.text).substr(begin - renderedByte, end - begin), true);
            partBegin = end;
          }

          paintPart(std::string_view(span.text).substr(partBegin - renderedByte), false);
          renderedByte = spanEnd;
        }

        continue;
      }
      const auto &image = std::get<ImageRow>(rows[index]);

      int count = 1;
      while (y + count < height && index + static_cast<std::size_t>(count) < rows.size()) {
        const auto *next = std::get_if<ImageRow>(&rows[index + static_cast<std::size_t>(count)]);

        if (!next || next->block != image.block)
          break;
        ++count;
      }
      if (!model_->preference.images) {
        addText({left, y + contentTop_}, "[Illustration hidden]", background_, model_->layout.options.columns);
      } else {
        try {
          prepareImage(image, {left + image.leading, y + contentTop_}, count, cell);
        } catch (const ReaderError &error) {
          addText({left, y + contentTop_}, std::string("[Illustration unavailable: ") + error.what() + "]", background_,
                  model_->layout.options.columns);
        }
      }
      y += count - 1;
    }
  }

  void prepareImage(const ImageRow &image, CellPoint local, int rows, PixelSize cell) {
    const int height = std::min(rows * cell.height, image.size.height - image.pixelY);
    if (height <= 0)
      return;

    const auto area =
      rect({geometry_.surface.origin().x + local.x, geometry_.surface.origin().y + local.y},
           {(image.size.width + cell.width - 1) / cell.width, (height + cell.height - 1) / cell.height});

    const auto clipped = area.intersection(readingClip_);

    if (clipped.empty())
      return;
    const int cropX = (clipped.origin().x - area.origin().x) * cell.width;
    const int cropY = (clipped.origin().y - area.origin().y) * cell.height;
    const int cropWidth = std::min(clipped.size().width * cell.width, image.size.width - cropX);
    const int cropHeight = std::min(clipped.size().height * cell.height, height - cropY);
    if (cropWidth <= 0 || cropHeight <= 0)
      return;

    const auto key = std::format("{}:{}:{}:{}:{}:{}:{}:{}", model_->bookGeneration, image.resource, image.size.width,
                                 image.size.height, image.pixelY + cropY, cropX, cropWidth, cropHeight);

    auto found = tiles_.find(key);
    std::shared_ptr<const std::string> payload;
    if (found != tiles_.end())
      payload = found->second;
    else {
      auto source = model_->images->decode(image.resource);
      auto scaled = scaleCrop(*source, image.size, image.pixelY + cropY, cropHeight);

      if (cropX || cropWidth != scaled.size.width) {
        RgbImage cropped{{cropWidth, cropHeight},
                         std::vector<std::uint8_t>(static_cast<std::size_t>(cropWidth) * cropHeight * 3)};
        for (int y = 0; y < cropHeight; ++y) {
          const auto begin = scaled.pixels.begin() + (static_cast<std::size_t>(y) * scaled.size.width + cropX) * 3;
          std::copy_n(begin, static_cast<std::size_t>(cropWidth) * 3,
                      cropped.pixels.begin() + static_cast<std::size_t>(y) * cropWidth * 3);
        }
        scaled = std::move(cropped);
      }
      payload = std::make_shared<const std::string>(encodeSixel(scaled));
      if (retained_ + payload->size() > MAX_TILE_CACHE) {
        tiles_.clear();
        retained_ = 0;
      }
      if (payload->size() <= MAX_TILE_CACHE) {
        tiles_[key] = payload;
        retained_ += payload->size();
      }
    }
    const auto opaque = rect(clipped.origin(), {cropWidth / cell.width, cropHeight / cell.height});

    raster_->images.push_back({clipped, std::move(payload), opaque});
  }

  std::shared_ptr<ReadingModel> model_;
  CellRect bounds_;
  CellRect readingClip_;
  NodeGeometry geometry_;
  WidthPolicy policy_;
  CellStyle background_{paperStyle()};
  std::vector<PaintRun> runs_;
  std::vector<std::pair<CellRect, CellStyle>> fills_;
  std::vector<LinkHit> links_;
  std::shared_ptr<RasterFrame> raster_;
  std::unordered_map<std::string, std::shared_ptr<const std::string>> tiles_;
  std::size_t retained_{};
  std::uint64_t revision_{};
  double wheel_{};
  int contentTop_{1};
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
    if (generation_ != model_->bookGeneration ||
        (recent_ ? !model_->recentVisible : (!model_->contents || !model_->contentsSidebar))) {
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
  explicit ReaderChrome(std::shared_ptr<ReadingModel> model) : model_(std::move(model)) {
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
  ui::Ref<ReaderPane> pane;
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
    const bool showContents = !showRecent && model_->contentsSidebar;
    const bool showCommands = !showRecent && !showContents && (wide_ ? sidebar : compactCommands);
    const bool showReading = !showRecent && (wide_ || !compactCommands);

    check(app.tree().setVisible(recentFrame.node(), showRecent));
    check(app.tree().setVisible(commandContainer.node(), showCommands));
    check(app.tree().setVisible(contentsFrame.node(), showContents));
    check(app.tree().setVisible(readingFrame.node(), showReading));

    SizePolicy policy = DEFAULT_VIEWPORT_POLICY;

    if (wide_) {
      policy.width = {.preferred = SIDEBAR_COLUMNS, .maximum = SIDEBAR_COLUMNS, .mode = SizeMode::FIXED};
    }

    check(setSizePolicy(app.tree(), commandContainer.node(), policy));
    check(setSizePolicy(app.tree(), contentsFrame.node(), policy));

    if (showContents && (menuHadFocus || (wasFullPageContents && bookHadFocus))) {
      checkFocus(contentsPane.focus());
    } else if ((!showContents && contentsHadFocus) || (!showCommands && menuHadFocus)) {
      checkFocus(pane.focus());
    }

    commandsVisible_ = showCommands;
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
    checkFocus(model_->contentsSidebar ? contentsPane.focus() : pane.focus());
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
      origin_ = model_->layout.anchor(model_->offset);
      originContents_ = model_->contents;
      visible_ = true;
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
    visible_ = false;
    model_->searchMatch = {};
    model_->pendingSearchJump = false;
    model_->notice.clear();

    if (!bar.clear()) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not clear book search.");
    }

    check(app_->tree().setVisible(bar.node(), false));

    if (cancel && generation_ == model_->bookGeneration) {
      model_->pendingAnchor = origin_;
      model_->dirty = true;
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
  Anchor origin_;
  std::string lastQuery_;
  bool visible_{}, originContents_{}, pendingReset_{};
};

// This public scene decorator prepares raster tiles from the same final geometry as Portals text.
class ReaderScene final : public ApplicationScene {
public:
  ReaderScene(ManagedScene &managed, ui::Ref<ReaderPane> pane, std::shared_ptr<ReadingModel> model,
              MixedTerminal &terminal, std::shared_ptr<ReaderChrome> chrome, std::shared_ptr<BookSearch> search,
              std::function<void()> synchronizeCommands)
      : managed_(managed), pane_(std::move(pane)), model_(std::move(model)), terminal_(terminal),
        chrome_(std::move(chrome)), search_(std::move(search)), synchronizeCommands_(std::move(synchronizeCommands)) {
  }

  std::expected<void, TreeError> prepare(Application &app, CellSize size) override {
    // Action updates may invalidate presenters; perform them before any tree borrow
    // or managed preparation, and only when presentation actually changes.
    ++model_->presentation;
    model_->terminalSize = size;
    chrome_->layout(app, size);
    synchronizeCommands_();

    return managed_.prepare(app, size);
  }

  std::expected<bool, TreeError> input(Application &app, const InputEvent &event) override {
    if (search_->input(event)) {
      return true;
    }

    const auto dispatched = managed_.input(app, event);

    if (!dispatched) {
      return dispatched;
    }

    // Preserve managed admission: Application must still route an unhandled
    // Escape to the focused editor after the reading notice is cleared.
    if (const auto *key = std::get_if<KeyEvent>(&event);
        key && key->action != KeyAction::RELEASE && key->key == InputKey::ESCAPE && !model_->notice.empty()) {
      model_->notice.clear();

      if (const auto result = app.tree().invalidate(pane_.node(), Invalidation::PAINT); !result) {
        return std::unexpected(result.error());
      }

      return dispatched;
    }

    return dispatched;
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
    if (auto result = chrome_->revealSelection(app, snapshot); !result) {
      return result;
    }

    search_->validate();

    const auto recentGeometry = snapshot.geometry(chrome_->recentPane.node());

    if (!recentGeometry) {
      return std::unexpected(recentGeometry.error());
    }

    if (recentGeometry->visible) {
      if (auto result = app.tree().edit(chrome_->recentPane.node(),
                                        [&](ContentsPane &view) {
                                          view.prepare(recentGeometry->geometry, app.widthPolicy());
                                        });
          !result) {
        return result;
      }
    }

    const auto contentsGeometry = snapshot.geometry(chrome_->contentsPane.node());

    if (!contentsGeometry) {
      return std::unexpected(contentsGeometry.error());
    }

    if (contentsGeometry->visible) {
      if (auto result = app.tree().edit(chrome_->contentsPane.node(),
                                        [&](ContentsPane &contents) {
                                          contents.prepare(contentsGeometry->geometry, app.widthPolicy());
                                        });
          !result) {
        return result;
      }
    }

    const auto geometry = snapshot.geometry(pane_.node());

    if (!geometry)
      return std::unexpected(geometry.error());

    return app.tree().edit(pane_.node(), [&](ReaderPane &pane) {
      pane.prepare(geometry->geometry, terminal_.cellSize(), app.widthPolicy());
      terminal_.setRasterFrame(pane.raster());
    });
  }

  std::expected<void, TreeError> completedLayout(Application &app) override {
    return managed_.completedLayout(app);
  }

  std::expected<void, TreeError> afterDispatch(Application &app) override {
    chrome_->serviceInput(app);

    if (model_->serviceComic()) {
      if (auto changed = app.tree().invalidate(pane_.node(), Invalidation::PAINT); !changed)
        return changed;
    }
    model_->save();
    search_->service();

    return managed_.afterDispatch(app);
  }

  bool hasPendingLayout() const noexcept override {
    return managed_.hasPendingLayout();
  }

  void stop(Application &app) override {
    model_->save();
    model_->retireComic();
    managed_.stop(app);
  }

private:
  ManagedScene &managed_;
  ui::Ref<ReaderPane> pane_;
  std::shared_ptr<ReadingModel> model_;
  MixedTerminal &terminal_;
  std::shared_ptr<ReaderChrome> chrome_;
  std::shared_ptr<BookSearch> search_;
  std::function<void()> synchronizeCommands_;
};
} // namespace

int runReader(const ReaderOptions &options) {
  if (options.comicWheelLines < 1 || options.comicWheelLines > MAX_COMIC_WHEEL_LINES) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Comic wheel lines must be between 1 and 20");
  }

  auto poolResult = BackgroundPool::create({.workers = 1, .pending = 1});

  if (!poolResult)
    throw ReaderError(ErrorCode::IO_ERROR, "Could not start Reader page worker.");

  auto pool = std::move(*poolResult);
  auto model = std::make_shared<ReadingModel>(options);
  auto terminal = openReaderTerminal({.cell = options.cell});
  auto chrome = std::make_shared<ReaderChrome>(model);
  auto search = std::make_shared<BookSearch>(model, chrome);

  ui::Ref<ReaderPane> pane = chrome->pane;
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
    chrome->read(*application);

    if (auto result = pane.focus(); !result) {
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
    if (auto result = application->tree().edit(pane.node(),
                                               [&](ReaderPane &view) {
                                                 view.cycleLink(reverse);
                                               });
        !result) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not select link.");
    }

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
      ui::hbox(ui::label("Path ").fitWidth(), ui::lineEdit(path, pathText(options.book)).flexX(1),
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
        ui::custom<ReaderPane>(pane, model)
          .onEvent([&](ReaderPane &view, const RoutedEvent &event) -> std::expected<EventReply, TreeError> {
            if (!view.event(event)) {
              return EventReply::IGNORED;
            }

            refresh();

            return EventReply::HANDLED;
          }).flexX(1).flexY(1).framed(chrome->readingFrame, "rounded"))
        .flexX(1).flexY(1)).flexX(1).flexY(1);
    // clang-format on
  });

  scene | ui::theme(nordTheme()) | ui::onKey(key::F10, quit) | ui::onKey("Ctrl+Q", quit) | ui::onKey("Ctrl+C", quit) |
    ui::onKey(key::F8, fit) | ui::onKey("Ctrl+Up", zoomIn) | ui::onKey("Ctrl+Down", zoomOut) |
    ui::onKey(key::F9, recent) | ui::onKey(key::F2, commands) | ui::onKey(key::F4, contents) |
    ui::onKey(key::F5, align) | ui::onKey(key::F7, images) | ui::onKey("Alt+Left", back) | ui::onKey("Ctrl+F", find) |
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
    ApplicationOptions run;
    run.backgroundExecutor = pool.get();

    return run;
  });
  if (auto result = scene.prepareChecked(); !result) {
    throw ReaderError(ErrorCode::IO_ERROR, "Could not prepare Portals scene.");
  }

  auto managed = scene.managed();
  const auto size = terminal->size();

  if (!managed || !application || !size) {
    throw ReaderError(ErrorCode::IO_ERROR, "Portals scene did not publish its application.");
  }

  // This guard retires model endpoints before Scene destroys its Application/tree.
  struct ComicRetirement {
    std::shared_ptr<ReadingModel> model;

    ~ComicRetirement() {
      model->retireComic();
    }
  } comicRetirement{model};

  model->bindComic(*application, pane.node(), *pool);
  chrome->layout(*application, *size);
  focusPane();

  ReaderScene prepared(managed->get(), pane, model, *terminal, chrome, search, synchronizeCommands);

  const auto result = application->run(prepared, *terminal);

  model->retireComic();
  pool->requestStop();
  pool->join();

  if (!result) {
    throw ReaderError(ErrorCode::IO_ERROR,
                      std::format("Reader session failed (phase {}, {}).", static_cast<int>(result.error().phase),
                                  std::visit(
                                    [](const auto &cause) -> std::string {
                                      using Cause = std::decay_t<decltype(cause)>;

                                      if constexpr (std::same_as<Cause, TerminalError>) {
                                        return std::format("terminal error {}, native {}", static_cast<int>(cause.kind),
                                                           cause.native_code);
                                      } else if constexpr (std::is_enum_v<Cause>) {
                                        return std::format("component error {}", static_cast<int>(cause));
                                      } else if constexpr (requires { cause.kind; }) {
                                        return std::format("component error {}", static_cast<int>(cause.kind));
                                      } else {
                                        return "component failure";
                                      }
                                    },
                                    result.error().cause)));
  }

  return 0;
}
} // namespace reader
