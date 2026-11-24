#include <algorithm>
#include <cmath>
#include <concepts>
#include <format>
#include <functional>
#include <limits>
#include <portals/layout_snapshot.hpp>
#include <portals/ui.hpp>
#include <portals/ui_style.hpp>
#include <reader/app.hpp>
#include <reader/image.hpp>
#include <reader/terminal.hpp>
#include <type_traits>

namespace reader {
namespace {
using namespace portals;
constexpr int PAGE_OVERLAP = 2;
constexpr std::size_t MAX_HISTORY = 128;
constexpr std::size_t MAX_TILE_CACHE = 8 * 1024 * 1024;

std::string pathText(const std::filesystem::path &path) {
  const auto bytes = path.u8string();
  return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}
std::filesystem::path textPath(std::string_view text) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t *>(text.data()), text.size()));
}
CellRect rect(CellPoint origin, CellSize size) {
  auto value = CellRect::from(origin, size);
  if (!value)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Reader geometry overflow.");
  return *value;
}
CellStyle paperStyle() { return {.foreground = RgbColor{216, 222, 233}, .background = RgbColor{46, 52, 64}}; }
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
    if (options.state)
      store_.emplace(options.stateDirectory);
    open(options.book);
  }
  void open(const std::filesystem::path &path) {
    auto next = std::make_shared<Document>(loadBook(path));
    std::optional<ReadingPosition> restored;
    std::string warning;
    if (options_.state) {
      try {
        restored = store_->load(next->source);
      } catch (const ReaderError &error) {
        warning = error.what();
      }
    }
    // Prepare the replacement before dropping the currently readable book.
    auto nextImages = std::make_unique<ImageStore>(next);
    save();
    document = std::move(next);
    images = std::move(nextImages);
    preference = restored.value_or(ReadingPosition{});
    if (options_.columns)
      preference.columns = *options_.columns;
    if (options_.alignment)
      preference.alignment = *options_.alignment;
    if (!options_.images)
      preference.images = false;
    pendingAnchor = preference.anchor;
    layout = {};
    offset = 0;
    contents = false;
    tocIndex = 0;
    history.clear();
    selectedLink.clear();
    notice = std::move(warning);
    ++bookGeneration;
    dirty = true;
    unsaved = true;
  }
  void ensureLayout(int columns, PixelSize cell, WidthPolicy policy) {
    columns = std::max(1, std::min(columns, preference.columns));
    if (!dirty && layout.options.columns == columns && layout.options.cell == cell &&
        layout.options.widthPolicy == policy)
      return;
    const auto anchor = pendingAnchor.value_or(layout.anchor(offset));
    LayoutOptions settings{
      .columns = columns, .cell = cell, .alignment = preference.alignment, .widthPolicy = policy};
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
    clamp();
  }
  void clamp() {
    const auto last = layout.rows.size() > pageRows ? layout.rows.size() - pageRows : 0;
    offset = std::min(offset, last);
  }
  void move(long long amount) {
    if (contents) {
      if (document->contents.empty())
        return;
      const auto next = std::clamp<long long>(static_cast<long long>(tocIndex) + amount, 0,
                                              static_cast<long long>(document->contents.size()) - 1);
      tocIndex = static_cast<std::size_t>(next);
    } else {
      const auto next = std::clamp<long long>(static_cast<long long>(offset) + amount, 0,
                                              static_cast<long long>(layout.rows.size()));
      offset = static_cast<std::size_t>(next);
      clamp();
      selectedLink.clear();
      unsaved = true;
    }
  }
  void edge(bool end) {
    if (contents)
      tocIndex = end && !document->contents.empty() ? document->contents.size() - 1 : 0;
    else {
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
    contents = false;
    offset = layout.restore({found->second, 0});
    clamp();
    selectedLink.clear();
    notice.clear();
    unsaved = true;
  }
  void back() {
    if (contents) {
      contents = false;
      return;
    }
    if (history.empty()) {
      notice = "No previous reading position.";
      return;
    }
    offset = layout.restore(history.back());
    history.pop_back();
    clamp();
    selectedLink.clear();
    unsaved = true;
  }
  void activate() {
    if (contents && !document->contents.empty())
      jump(document->contents[tocIndex].target);
    else if (!selectedLink.empty())
      jump(selectedLink);
  }
  void cycleAlignment() {
    preference.alignment = static_cast<Alignment>((static_cast<int>(preference.alignment) + 1) % 4);
    dirty = unsaved = true;
  }
  void toggleImages() {
    preference.images = !preference.images;
    dirty = unsaved = true;
  }
  void save() {
    if (!document || !options_.state || !unsaved)
      return;
    auto value = preference;
    value.anchor = pendingAnchor.value_or(layout.anchor(offset));
    try {
      store_->save(document->source, value);
      unsaved = false;
    } catch (const ReaderError &error) {
      notice = std::string("Position not saved: ") + error.what();
    }
  }
  std::shared_ptr<const Document> document;
  std::unique_ptr<ImageStore> images;
  ReadingPosition preference;
  Layout layout;
  std::size_t offset{}, pageRows{1}, tocIndex{};
  std::uint64_t bookGeneration{}, presentation{};
  CellSize terminalSize;
  bool contents{}, dirty{true}, unsaved{};
  std::optional<Anchor> pendingAnchor;
  std::vector<Anchor> history;
  std::string selectedLink, notice;

private:
  ReaderOptions options_;
  std::optional<PositionStore> store_;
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
      : SizedWidget(DEFAULT_VIEWPORT_POLICY), model_(std::move(model)) {}
  std::expected<CellSize, TreeError> measure(CellSize available) override { return available.normalized(); }
  std::expected<void, TreeError> arrange(CellRect area) override {
    bounds_ = rect({}, area.size());
    return {};
  }
  void prepare(const NodeGeometry &geometry, PixelSize cell, WidthPolicy policy) {
    runs_.clear();
    links_.clear();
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
    const CellPoint localOrigin{origin.x - geometry.surface.origin().x,
                                origin.y - geometry.surface.origin().y};
    contentTop_ = localOrigin.y + 1;
    if (size.width < 2 || size.height < 3) {
      addText(localOrigin, model_->presentation % 2 ? ">" : ":", background_, 1);
      return;
    }
    // A wide grapheme needs two cells even when the usual side padding cannot fit.
    const int width = std::max(2, size.width - 2);
    const int height = std::max(0, size.height - 2);
    model_->pageRows = static_cast<std::size_t>(std::max(1, height));
    model_->ensureLayout(width, cell, policy);
    model_->clamp();
    const int left = localOrigin.x + std::max(0, (size.width - model_->layout.options.columns) / 2);
    if (model_->contents)
      prepareContents(left, height);
    else
      prepareBook(left, height, cell);
    const auto footer =
      model_->notice.empty()
        ? std::format("Book {} | row {}/{} | {} | {}", model_->bookGeneration, model_->offset + 1,
                      model_->layout.rows.size(), alignmentName(model_->preference.alignment),
                      model_->contents ? "contents" : "F6 links / Alt+Left back")
        : model_->notice;
    // A reserved visible cell changes once per prepared frame, including image-only scrolls.
    // FrameWriter skips empty cell diffs, so raster delivery must not depend on status text.
    addText(localOrigin, model_->presentation % 2 ? ">" : ":", background_, 1);
    if (size.height > 1)
      addText({localOrigin.x, localOrigin.y + size.height - 1}, footer, background_, size.width);
  }
  std::expected<void, TreeError> paint(PaintContext &context) override {
    const RenderCommand fill = FillCommand{bounds_, bounds_, background_};
    if (auto result = context.submit(std::span(&fill, 1)); !result)
      return result;
    for (const auto &run : runs_) {
      const RenderCommand text = TextCommand{run.origin, run.text, bounds_, run.style};
      if (auto result = context.submit(std::span(&text, 1)); !result)
        return result;
    }
    return {};
  }
  std::shared_ptr<const RasterFrame> raster() const { return raster_; }
  void cycleLink(bool reverse) {
    std::vector<std::string> targets;
    for (const auto &link : links_)
      if (std::find(targets.begin(), targets.end(), link.target) == targets.end())
        targets.push_back(link.target);
    if (targets.empty()) {
      model_->notice = "No internal links on this page.";
      return;
    }
    const auto found = std::find(targets.begin(), targets.end(), model_->selectedLink);
    std::size_t index = found == targets.end() ? (reverse ? 0 : targets.size() - 1)
                                               : static_cast<std::size_t>(found - targets.begin());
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
      case Action::ACTIVATE:
        model_->activate();
        return true;
      case Action::MOVE_LEFT:
        if (action->modifiers.alt) {
          model_->back();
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
        model_->move(page);
        return true;
      }
      if (key->key == InputKey::PAGE_UP) {
        model_->move(-page);
        return true;
      }
      if (key->key == InputKey::LEFT && key->modifiers.alt) {
        model_->back();
        return true;
      }
    }
    if (const auto *text = std::get_if<TextInputEvent>(&event)) {
      if (text->scalar == U' ' && !text->modifiers.alt && !text->modifiers.control) {
        model_->move(static_cast<long long>(std::max<std::size_t>(
          1, model_->pageRows - std::min<std::size_t>(PAGE_OVERLAP, model_->pageRows - 1))));
        return true;
      }
    }
    if (const auto *mouse = std::get_if<MouseInputEvent>(&event)) {
      if (mouse->action == MouseAction::SCROLL &&
          (mouse->button == MouseButton::WHEEL_UP || mouse->button == MouseButton::WHEEL_DOWN)) {
        wheel_ += (mouse->button == MouseButton::WHEEL_UP ? -1 : 1) * mouse->wheelDelta * 3;
        const auto rows = static_cast<long long>(wheel_);
        wheel_ -= static_cast<double>(rows);
        model_->move(rows);
        return true;
      }
      if (mouse->action == MouseAction::PRESS && mouse->button == MouseButton::LEFT) {
        const CellPoint local{mouse->column - geometry_.surface.origin().x,
                              mouse->row - geometry_.surface.origin().y};
        if (model_->contents) {
          const auto first = model_->tocIndex / model_->pageRows * model_->pageRows;
          const auto index = first + static_cast<std::size_t>(std::max(0, local.y - contentTop_));
          if (local.y >= contentTop_ && local.y < contentTop_ + static_cast<int>(model_->pageRows) &&
              index < model_->document->contents.size()) {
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
      addText({left, contentTop_}, "No contents available. F4 returns to reading.", background_,
              model_->layout.options.columns);
      return;
    }
    const auto first = model_->tocIndex / model_->pageRows * model_->pageRows;
    for (int y = 0; y < height && first + static_cast<std::size_t>(y) < entries.size(); ++y) {
      const auto index = first + static_cast<std::size_t>(y);
      const auto &entry = entries[index];
      auto style = background_;
      if (index == model_->tocIndex) {
        style = computedStyle() ? computedStyle()->selected : background_;
        style.bold = true;
      }
      const auto indent = std::min<int>(static_cast<int>(std::min<unsigned>(entry.depth, 12)) * 2,
                                        model_->layout.options.columns / 2);
      addText({left, y + contentTop_}, std::string(static_cast<std::size_t>(indent), ' ') + entry.title,
              style, model_->layout.options.columns);
    }
  }
  void prepareBook(int left, int height, PixelSize cell) {
    const auto &rows = model_->layout.rows;
    for (int y = 0; y < height && model_->offset + static_cast<std::size_t>(y) < rows.size(); ++y) {
      const auto index = model_->offset + static_cast<std::size_t>(y);
      if (const auto *text = std::get_if<TextRow>(&rows[index])) {
        int x = left + text->leading;
        for (const auto &span : text->spans) {
          auto style = background_;
          style.bold |= span.bold;
          style.italic |= span.italic;
          style.underline |= span.underline || !span.link.empty();
          if (!span.link.empty())
            style.foreground = RgbColor{136, 192, 208};
          if (!span.link.empty() && span.link == model_->selectedLink) {
            style.background = RgbColor{67, 76, 94};
            style.bold = true;
          }
          const auto count = runs_.size();
          addText({x, y + contentTop_}, span.text, style, std::max(0, bounds_.size().width - x));
          const auto cells = runs_.size() == count ? 0 : runs_.back().text.measure();
          if (!span.link.empty() && cells > 0)
            links_.push_back({rect({x, y + contentTop_}, {cells, 1}), span.link});
          x += cells;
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
        addText({left, y + contentTop_}, "[Illustration hidden]", background_,
                model_->layout.options.columns);
      } else {
        try {
          prepareImage(image, {left + image.leading, y + contentTop_}, count, cell);
        } catch (const ReaderError &error) {
          addText({left, y + contentTop_}, std::string("[Illustration unavailable: ") + error.what() + "]",
                  background_, model_->layout.options.columns);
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
    const auto clipped = area.intersection(geometry_.clip);
    if (clipped.empty())
      return;
    const int cropX = (clipped.origin().x - area.origin().x) * cell.width;
    const int cropY = (clipped.origin().y - area.origin().y) * cell.height;
    const int cropWidth = std::min(clipped.size().width * cell.width, image.size.width - cropX);
    const int cropHeight = std::min(clipped.size().height * cell.height, height - cropY);
    if (cropWidth <= 0 || cropHeight <= 0)
      return;
    const auto key =
      std::format("{}:{}:{}:{}:{}:{}:{}:{}", model_->bookGeneration, image.resource, image.size.width,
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
          const auto begin =
            scaled.pixels.begin() + (static_cast<std::size_t>(y) * scaled.size.width + cropX) * 3;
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
    raster_->images.push_back({clipped, std::move(payload)});
  }
  std::shared_ptr<ReadingModel> model_;
  CellRect bounds_;
  NodeGeometry geometry_;
  WidthPolicy policy_;
  CellStyle background_{paperStyle()};
  std::vector<PaintRun> runs_;
  std::vector<LinkHit> links_;
  std::shared_ptr<RasterFrame> raster_;
  std::unordered_map<std::string, std::shared_ptr<const std::string>> tiles_;
  std::size_t retained_{};
  std::uint64_t revision_{};
  double wheel_{};
  int contentTop_{1};
};

// This public scene decorator prepares raster tiles from the same final geometry as Portals text.
class ReaderScene final : public ApplicationScene {
public:
  ReaderScene(ManagedScene &managed, ui::Ref<ReaderPane> pane, std::shared_ptr<ReadingModel> model,
              MixedTerminal &terminal)
      : managed_(managed), pane_(std::move(pane)), model_(std::move(model)), terminal_(terminal) {}
  std::expected<void, TreeError> prepare(Application &app, CellSize size) override {
    ++model_->presentation;
    model_->terminalSize = size;
    return managed_.prepare(app, size);
  }
  std::expected<bool, TreeError> input(Application &app, const InputEvent &event) override {
    return managed_.input(app, event);
  }
  bool usesPreparedLayout() const noexcept override { return true; }
  bool usesGeometrySnapshot() const noexcept override { return true; }
  bool requiresPointerMotion() const noexcept override { return managed_.requiresPointerMotion(); }
  bool requiresBackgroundExecutor() const noexcept override { return managed_.requiresBackgroundExecutor(); }
  std::expected<void, TreeError> prepareViews(Application &app, const LayoutSnapshot &snapshot) override {
    if (auto result = managed_.prepareViews(app, snapshot); !result)
      return result;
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
    model_->save();
    return managed_.afterDispatch(app);
  }
  bool hasPendingLayout() const noexcept override { return managed_.hasPendingLayout(); }
  void stop(Application &app) override {
    model_->save();
    managed_.stop(app);
  }

private:
  ManagedScene &managed_;
  ui::Ref<ReaderPane> pane_;
  std::shared_ptr<ReadingModel> model_;
  MixedTerminal &terminal_;
};
} // namespace

int runReader(const ReaderOptions &options) {
  auto model = std::make_shared<ReadingModel>(options);
  auto terminal = openReaderTerminal({.cell = options.cell});
  ui::Ref<ReaderPane> pane;
  ui::Ref<LineEdit> path;
  Application *application{};
  ui::ActionSet actions;
  auto refresh = [&] {
    if (application) {
      if (auto result = application->tree().invalidate(pane.node(), Invalidation::PAINT); !result)
        throw ReaderError(ErrorCode::IO_ERROR, "Could not invalidate Reader view.");
    }
  };
  auto focusPane = [&] {
    if (auto result = pane.focus(); !result)
      throw ReaderError(ErrorCode::IO_ERROR, "Could not focus reading pane.");
  };
  auto open = actions.action("open", ui::Action{{.caption = "Open book", .shortcut = "Ctrl+O"}, [&] {
                                                  try {
                                                    const auto value = path.text().get();
                                                    if (!value)
                                                      throw ReaderError(ErrorCode::IO_ERROR,
                                                                        "Could not read book path.");
                                                    model->open(textPath(*value));
                                                    focusPane();
                                                  } catch (const ReaderError &error) {
                                                    model->notice = error.what();
                                                  }
                                                  refresh();
                                                }});
  auto contents = actions.action("contents", ui::Action{{.caption = "Contents", .shortcut = "F4"}, [&] {
                                                          model->contents = !model->contents;
                                                          focusPane();
                                                          refresh();
                                                        }});
  auto align = actions.action("alignment", ui::Action{{.caption = "Alignment", .shortcut = "F5"}, [&] {
                                                        model->cycleAlignment();
                                                        refresh();
                                                      }});
  auto images = actions.action("images", ui::Action{{.caption = "Show/hide images"}, [&] {
                                                      model->toggleImages();
                                                      refresh();
                                                    }});
  auto back = actions.action("back", ui::Action{{.caption = "Back", .shortcut = "Alt+Left"}, [&] {
                                                  model->back();
                                                  focusPane();
                                                  refresh();
                                                }});
  auto quit = actions.action(
    "quit", ui::Action{{.caption = "Quit", .shortcut = "F10"}, [&] { application->requestStop(); }});
  auto scene = ui::scene([&](ManagedScene &, Application &app) {
    application = &app;
    return ui::vbox(
             ui::hbox(ui::label("Book ").fitWidth(), ui::lineEdit(path, pathText(options.book)).flexX(1),
                      ui::button(open).fitWidth()),
             ui::hbox(ui::menu({open, contents, align, images, back, quit})
                        .width(24)
                        .minWidth(0)
                        .framed("rounded", "Commands"),
                      ui::custom<ReaderPane>(pane, model)
                        .onEvent([&](ReaderPane &view,
                                     const RoutedEvent &event) -> std::expected<EventReply, TreeError> {
                          if (!view.event(event))
                            return EventReply::IGNORED;
                          refresh();
                          return EventReply::HANDLED;
                        })
                        .flexX(1)
                        .flexY(1)
                        .framed("rounded", "Reading"))
               .flexX(1)
               .flexY(1),
             ui::label("Tab focus | PgUp/PgDn scroll | F4 contents | F6 links | Enter follow | F10 quit")
               .height(1))
      .flexX(1)
      .flexY(1);
  });
  scene | ui::theme(nordTheme()) | ui::onKey(key::F10, quit) | ui::onKey("Ctrl+Q", quit) |
    ui::onKey("Ctrl+C", quit) | ui::onKey(key::F4, contents) | ui::onKey(key::F5, align) |
    ui::onKey("Alt+Left", back) |
    ui::onKey(key::F6,
              [&] {
                if (auto result =
                      application->tree().edit(pane.node(), [](ReaderPane &view) { view.cycleLink(false); });
                    !result)
                  throw ReaderError(ErrorCode::IO_ERROR, "Could not select link.");
                focusPane();
                refresh();
              }) |
    ui::onKey("Shift+F6",
              [&] {
                if (auto result =
                      application->tree().edit(pane.node(), [](ReaderPane &view) { view.cycleLink(true); });
                    !result)
                  throw ReaderError(ErrorCode::IO_ERROR, "Could not select link.");
                focusPane();
                refresh();
              }) |
    ui::onKey("Ctrl+O", [&] {
      if (auto result = path.focus(); !result)
        throw ReaderError(ErrorCode::IO_ERROR, "Could not focus path.");
    });
  if (auto result = scene.prepareChecked(); !result)
    throw ReaderError(ErrorCode::IO_ERROR, "Could not prepare Portals scene.");
  auto managed = scene.managed();
  if (!managed || !application)
    throw ReaderError(ErrorCode::IO_ERROR, "Portals scene did not publish its application.");
  focusPane();
  ReaderScene prepared(managed->get(), pane, model, *terminal);
  const auto result = application->run(prepared, *terminal);
  if (!result)
    throw ReaderError(
      ErrorCode::IO_ERROR,
      std::format("Reader session failed (phase {}, {}).", static_cast<int>(result.error().phase),
                  std::visit(
                    [](const auto &cause) -> std::string {
                      using Cause = std::decay_t<decltype(cause)>;
                      if constexpr (std::same_as<Cause, TerminalError>)
                        return std::format("terminal error {}, native {}", static_cast<int>(cause.kind),
                                           cause.native_code);
                      else if constexpr (std::is_enum_v<Cause>)
                        return std::format("component error {}", static_cast<int>(cause));
                      else if constexpr (requires { cause.kind; })
                        return std::format("component error {}", static_cast<int>(cause.kind));
                      else
                        return "component failure";
                    },
                    result.error().cause)));
  return 0;
}
} // namespace reader
