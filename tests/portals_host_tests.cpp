// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

// Exercise the private domain controller without exporting a production testing API.
// Link the same dependencies as reader_app, but compile app.cpp only through this test.
#include "../src/ui/app.cpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <portals/layout_snapshot.hpp>
#include <thread>

namespace {
using namespace reader;
using namespace portals;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

void managedRunnerFailures() {
  const TerminalError geometry{TerminalErrorKind::INPUT_PROTOCOL, 0, 0, TerminalProtocolIssue::RASTER_GEOMETRY_CHANGED};
  const ApplicationError runner{ApplicationPhase::INPUT, geometry};
  ManagedError failure{ManagedPhase::RUN, {}, runner, runner};

  check(reopenForGeometryChange(failure), "Pure native geometry invalidation must reopen the terminal session");
  failure.phase = ManagedPhase::INPUT;
  check(!reopenForGeometryChange(failure), "Managed input primary must not be hidden by a geometry failure");
  failure.phase = ManagedPhase::RUN;
  failure.cause = TreeError::CALLBACK_FAILED;
  check(!reopenForGeometryChange(failure), "Callback primary must survive a nested geometry runner failure");
  check(managedFailureText(failure).find("runner phase") != std::string::npos,
        "Managed failure text must retain the nested runner error");
  failure.cause = runner;
  failure.cleanup = TreeError::DEPTH_LIMIT;
  check(!reopenForGeometryChange(failure), "Cleanup failure must prohibit a silent geometry reopen");
  check(managedFailureText(failure).find("cleanup error") != std::string::npos,
        "Managed failure text must retain cleanup failure");
  failure.cleanup.reset();
  failure.application->restoration = TerminalError{TerminalErrorKind::SYSTEM, 71};
  check(!reopenForGeometryChange(failure), "Nested terminal restoration failure must prohibit geometry reopen");
  failure.application->restoration.reset();
  std::get<ApplicationError>(failure.cause).restoration = TerminalError{TerminalErrorKind::SYSTEM, 72};
  check(!reopenForGeometryChange(failure), "Primary terminal restoration failure must prohibit geometry reopen");
  check(managedFailureText(failure).find("restoration error") != std::string::npos,
        "Managed failure text must retain terminal restoration failure");
  failure.cause = ApplicationError{ApplicationPhase::INPUT, TerminalError{TerminalErrorKind::SYSTEM, 9}};
  check(!reopenForGeometryChange(failure), "Other native failures must remain terminal errors");
}

class ColdPages final : public PageSource {
public:
  const std::filesystem::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  BookFormat format() const noexcept override {
    return BookFormat::CBZ;
  }

  std::span<const PageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return 7;
  }

  std::shared_ptr<const RgbImage> renderPage(std::size_t, const Limits &, const PagePixelAdmission &,
                                             std::stop_token) const override {
    ++renders;
    throw std::runtime_error("Domain navigation unexpectedly decoded a page");
  }

  mutable unsigned renders{};

private:
  std::filesystem::path path_{"fixture.cbz"};
  std::string title_{"Cold pages"};
  std::vector<PageInfo> pages_{{"first.png", 1}, {"second.png", 1}, {"last.png", 1}};
};

class SolidPages final : public PageSource {
public:
  const std::filesystem::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  BookFormat format() const noexcept override {
    return BookFormat::CBZ;
  }

  std::span<const PageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return 11;
  }

  std::shared_ptr<const RgbImage> renderPage(std::size_t, const Limits &, const PagePixelAdmission &admit,
                                             std::stop_token) const override {
    admit(100 * 1000 * 3);
    auto result = std::make_shared<RgbImage>();
    result->size = {100, 1000};
    result->pixels.resize(100 * 1000 * 3);
    return result;
  }

private:
  std::filesystem::path path_{"solid.cbz"};
  std::string title_{"Solid pages"};
  std::vector<PageInfo> pages_{{"first.png", 1}, {"second.png", 1}, {"last.png", 1}};
};

class Executor final : public BackgroundExecutor {
public:
  std::shared_ptr<BackgroundJob> job;
  std::uint64_t epoch{};

  std::expected<BackgroundTicket, BackgroundError> submit(std::unique_ptr<BackgroundJob> &input) override {
    if (job)
      return std::unexpected(BackgroundError::WOULD_BLOCK);
    job = std::move(input);
    return BackgroundTicket(job);
  }

  void service() noexcept override {
  }

  std::uint64_t capacityEpoch() const noexcept override {
    return epoch;
  }

  void runOne() {
    auto running = std::exchange(job, {});
    if (!running)
      return;
    std::expected<void, AsyncError> result;
    std::thread worker([&] {
      running->run(running->stopToken());
      result = running->publish();
    });
    worker.join();
    check(result || result.error() == AsyncError::CANCELLED || result.error() == AsyncError::CLOSED,
          "Worker result could not be published");
    ++epoch;
  }
};

class NoOutputRenderer final : public RasterRenderer {
public:
  RasterWriterProfile profile() const noexcept override {
    return {1, 1, true, true, true, true};
  }

  std::expected<RasterPayload, SceneWriterError> prepare(const RasterCommand &, RasterPreparation &,
                                                         std::stop_token) override {
    return std::unexpected(SceneWriterError{SceneWriterErrorKind::PREPARATION_FAILED});
  }
};

struct ModelFixture {
  std::shared_ptr<SourceBudget> root;
  std::shared_ptr<RasterContext> raster;
  std::shared_ptr<ReadingModel> model;

  ModelFixture(const std::filesystem::path &fixture, const std::filesystem::path &state = {},
               std::optional<int> columns = {}) {
    root = ReadingModel::require(SourceBudget::create({.maxBytes = 128 * 1024 * 1024}), "fixture budget");
    raster =
      std::make_shared<RasterContext>(ReadingModel::require(RasterContext::create({.budget = root}), "fixture raster"));
    ReaderOptions options;
    options.book = fixture;
    options.columns = columns;
    options.state = !state.empty();
    options.stateDirectory = state;
    options.syntax.mode = SyntaxMode::OFF;
    model = std::make_shared<ReadingModel>(options, root, raster);
  }

  void paged() {
    model->comic = std::make_shared<SolidPages>();
    model->comicPage = 1;
    model->comicView.fit = PageFit::WIDTH;
    model->comicView.zoomPercent = 100;
    model->preference.images = true;
    model->pageSource = ReadingModel::require(createPortalsPage(model->comic, 1, root, raster), "fixture page source");
    model->pageChanged = true;
    model->pendingComicFraction.reset();
  }
};

struct SceneFixture {
  ModelFixture &book;
  Executor executor;
  ui::ActionSet actions;
  std::unique_ptr<Application> app;
  std::unique_ptr<ManagedScene> managed;
  std::shared_ptr<ReaderChrome> chrome;
  std::shared_ptr<BookSearch> search;
  std::unique_ptr<ReaderScene> scene;
  CellSize size{80, 24};
  std::string imageGeometry;

  explicit SceneFixture(ModelFixture &fixture) : book(fixture) {
    ApplicationOptions options;
    options.backgroundExecutor = &executor;
    options.raster.emplace();
    options.raster->renderer = std::make_shared<NoOutputRenderer>();
    options.raster->writer.profile = options.raster->renderer->profile();
    options.raster->writer.geometry = {{1, 2}, 1, RasterGeometryProvenance::EXPLICIT_OVERRIDE, book.raster->domainId()};
    options.raster->writer.limits.max_output_bytes = options.terminal.max_output_bytes;
    options.raster->writer.output_capacity_bytes = options.terminal.max_output_bytes;
    app = ReadingModel::require(Application::create(options), "fixture application");
    managed = ReadingModel::require(ManagedScene::create(*app), "fixture managed scene");
    chrome = std::make_shared<ReaderChrome>(book.model);
    chrome->menuActions.push_back(actions.action("fixture", ui::Action{{.caption = "Fixture command"}, [] {
                                                                       }}));
    search = std::make_shared<BookSearch>(book.model, chrome);
    search->attach(*managed, *app);
    const auto pane = chrome->pane;
    ReadingModel::require(
      ui::mount(
        *managed,
        ui::vbox(
          ui::findBar(search->bar, search->source(), BookSearchProjection{}, "", search->configuration())
            .visible(false),
          ui::hbox(
            ui::vbox(
              chrome->commandContainer,
              ui::scrollArea(chrome->commandScroll, ui::menu(chrome->menu, chrome->menuActions).flexX(1)).flexY(1)),
            ui::custom<ContentsPane>(chrome->contentsPane, book.model)
              .onEvent([](ContentsPane &view, const RoutedEvent &event) -> std::expected<EventReply, TreeError> {
                return view.event(event) == ContentsInput::IGNORED ? EventReply::IGNORED : EventReply::HANDLED;
              })
              .flexX(1)
              .flexY(1)
              .framed(chrome->contentsFrame, "rounded")
              .visible(false),
            ui::custom<ContentsPane>(chrome->recentPane, book.model, true)
              .onEvent([](ContentsPane &view, const RoutedEvent &event) -> std::expected<EventReply, TreeError> {
                return view.event(event) == ContentsInput::IGNORED ? EventReply::IGNORED : EventReply::HANDLED;
              })
              .flexX(1)
              .flexY(1)
              .framed(chrome->recentFrame, "rounded")
              .visible(false),
            ui::vbox(pane.body,
                     ui::overlay(ui::mixedDocument(pane.text, book.model->sdk->source(), book.model->sdk->revision())
                                   .flex(1)
                                   .visible(!book.model->comic),
                                 ui::imageViewport(pane.image, book.model->pageSource)
                                   .flex(1)
                                   .visible(static_cast<bool>(book.model->comic)))
                       .flex(1),
                     ui::label(pane.status, "fixture")
                       .framed(FrameOptions{.sides = {.top = true, .right = false, .bottom = false, .left = false}})
                       .height(2))
              .flex(1)
              .framed(chrome->readingFrame, "rounded"))
            .flex(1))),
      "fixture widgets");
    scene = std::make_unique<ReaderScene>(
      *managed, pane, book.model, chrome, search,
      [] {
      },
      PixelSize{1, 2},
      [] {
      });
  }

  ~SceneFixture() {
    if (scene)
      scene->stop(*app);
    scene.reset();
    managed.reset();
    executor.runOne();
    app.reset();
  }

  void afterDispatch() {
    ReadingModel::require(app->scheduler().dispatch(), "fixture UI dispatch");
    ReadingModel::require(scene->afterDispatch(*app), "fixture host afterDispatch");
  }

  void pump() {
    afterDispatch();
    ReadingModel::require(scene->prepare(*app, size), "fixture prepare");
    const auto bounds = ReadingModel::require(CellRect::from({}, size), "fixture bounds");
    for (unsigned pass = 0; pass != 4; ++pass) {
      ReadingModel::require(app->tree().consumeFrameRequest(), "fixture frame request");
      std::optional<LayoutSnapshot> snapshot;
      ReadingModel::require(app->tree().frame([&] {
        ReadingModel::require(layoutTree(app->tree(), app->root(), bounds, bounds), "fixture layout");
        snapshot = ReadingModel::require(
          LayoutSnapshot::capture(app->tree(), app->root(), LayoutSnapshotProfile::GEOMETRY), "fixture snapshot");
      }),
                            "fixture tree frame");
      const auto image = ReadingModel::require(snapshot->geometry(chrome->pane.image.node()), "fixture image geometry");
      imageGeometry = std::format(
        "visible={}, valid={}, local={}x{}, surface={}x{}, clip={}x{}", image.visible, image.geometry.valid,
        image.geometry.local.size().width, image.geometry.local.size().height, image.geometry.surface.size().width,
        image.geometry.surface.size().height, image.geometry.clip.size().width, image.geometry.clip.size().height);
      ReadingModel::require(scene->prepareViews(*app, *snapshot), "fixture views");
      if (ReadingModel::require(app->tree().consumeFrameRequest(), "fixture next frame") != Invalidation::LAYOUT)
        break;
    }
  }

  void settle() {
    for (unsigned turn = 0; turn != 12; ++turn) {
      pump();
      executor.runOne();
    }
    pump();
  }
};

struct StateDirectory {
  std::filesystem::path path;

  StateDirectory() {
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() / ("reader-sdk-host-state-" + std::to_string(tick));
    check(std::filesystem::create_directory(path), "Could not create isolated state fixture");
  }

  ~StateDirectory() {
    if (path.parent_path() == std::filesystem::temp_directory_path()) {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
  }

  std::filesystem::path position() const {
    for (const auto &entry : std::filesystem::directory_iterator(path)) {
      if (entry.path().extension() != ".xml")
        continue;
      std::ifstream input(entry.path());
      std::string bytes((std::istreambuf_iterator<char>(input)), {});
      if (bytes.find("<position") != std::string::npos)
        return entry.path();
    }
    throw std::runtime_error("Fixture position was not saved");
  }
};

void requestedTextColumns() {
  check(documentViewportColumns(std::numeric_limits<int>::max()) == std::numeric_limits<int>::max(),
        "Direct C++ column requests must not overflow the SDK gutter allocation");
  StateDirectory fixture;
  const auto file = fixture.path / "exact-columns.txt";
  {
    std::ofstream output(file, std::ios::binary);
    output << std::string(80, 'A') << 'B' << std::string(4000, 'x');
    check(static_cast<bool>(output), "Could not write original exact-width fixture");
  }
  ModelFixture book(file, {}, 80);
  SceneFixture scene(book);
  scene.size = {160, 30};
  scene.settle();
  ReadingModel::require(scrollMixedDocument(*scene.managed, scene.chrome->pane.text.node(), 1),
                        "Scroll one actual wrapped text row");
  scene.settle();
  const auto status = ReadingModel::require(mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()),
                                            "Read exact-width committed mark");
  check(status.anchor && !status.preparing && !status.error, "Exact-width text fixture did not commit");
  const auto *mark = std::get_if<MixedTextPosition>(&status.anchor->position);
  check(mark, "Expected a text mark after scrolling one actual wrapped row");
  std::cout << "Requested text columns=80, observed next-row byte=" << mark->byteOffset << '\n';
  check(mark->byteOffset == 80, "--columns 80 must keep all 80 ASCII cells on the first wrapped row");
}

void invalidSavedByteDoesNotBlockOpening() {
  StateDirectory state;
  const auto file = state.path / "canonical-bookmark.fb2";
  {
    std::ofstream output(file, std::ios::binary);
    output << "<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\">"
              "<description><title-info><book-title>Bookmark test</book-title></title-info></description>"
              "<body><section><p>e&#x301;x</p></section></body></FictionBook>";
    check(static_cast<bool>(output), "Could not write original bookmark fixture");
  }
  auto parsed = loadBook(file);
  std::size_t target{};
  bool found{};
  for (std::size_t index = 0; index < parsed.blocks.size(); ++index) {
    const auto *paragraph = std::get_if<Paragraph>(&parsed.blocks[index]);
    if (paragraph && paragraphLayoutText(*paragraph) == "e\xCC\x81x") {
      target = index;
      found = true;
      break;
    }
  }
  check(found, "Canonical combining fixture is missing");
  auto root = ReadingModel::require(SourceBudget::create({.maxBytes = 64 * 1024 * 1024}), "bookmark budget");
  auto raster =
    std::make_shared<RasterContext>(ReadingModel::require(RasterContext::create({.budget = root}), "bookmark raster"));
  ReaderOptions options;
  options.book = file;
  options.stateDirectory = state.path;
  options.syntax.mode = SyntaxMode::OFF;
  PositionStore store(state.path);

  for (const auto offset : {std::uint64_t{1}, std::numeric_limits<std::uint64_t>::max(), std::uint64_t{3}}) {
    ReadingPosition saved;
    saved.anchor = {target, 0};
    saved.textByteOffset = offset;
    store.save(file, saved);
    ReadingModel restored(options, root, raster);
    const auto position = restored.bookmark();
    check(position.anchor.block == target && position.textByteOffset == (offset == 3 ? 3 : 0),
          "Invalid saved byte must fall back while valid canonical bytes remain exact");
    check(restored.notice.empty() == (offset == 3), "Only an invalid saved byte should report fallback");
  }
}

void scenePageIntents(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  book.paged();
  SceneFixture scene(book);
  scene.settle();
  auto &model = *book.model;
  if (!model.comicReady || !model.comicPlacement || !model.comicPlacement->atTop) {
    const auto status = ReadingModel::require(imageViewportStatus(scene.app->tree(), scene.chrome->pane.image.node()),
                                              "Initial SDK status");
    const auto usage = book.root->usage();
    std::cerr << std::format(
      "Initial page: ready={}, committed={}, preparing={}, error={}, mode={}, requestedPan=({},{}), hostPage={}, "
      "hostSettings={}, hostPan=({},{}), pendingFraction={}, queuedJob={}, rootBytes={}, rootWork={}, notice={}\n",
      model.comicReady, status.committed.has_value(), status.preparing,
      status.error ? static_cast<int>(*status.error) : -1, static_cast<int>(status.requested.mode),
      status.requested.pan.x, status.requested.pan.y, model.pageChanged, model.settingsChanged, model.pendingPan.x,
      model.pendingPan.y, model.pendingComicFraction.has_value(), static_cast<bool>(scene.executor.job), usage.bytes,
      usage.work, model.notice);
    std::cerr << "Image geometry: " << scene.imageGeometry << '\n';
    if (status.committed)
      std::cerr << std::format("Committed pan=({},{}), crop={}x{}, scaled={}x{}, atTop={}\n", status.committed->pan.x,
                               status.committed->pan.y, status.committed->crop.width, status.committed->crop.height,
                               status.committed->scaledExtent.width, status.committed->scaledExtent.height,
                               status.committed->atTop);
  }
  check(model.comicReady && model.comicPlacement && model.comicPlacement->atTop,
        "Initial committed page is not at top");
  model.move(1);
  scene.afterDispatch();
  check(!model.comicReady, "Old committed frame reopened readiness before deferred pan preparation");
  model.move(-1);
  scene.afterDispatch();
  check(model.comicPage == 1 && !model.comicReady, "Opposite input skipped a page before pan intent committed");
  scene.settle();
  check(model.comicReady && !model.comicPlacement->atTop, "Pan did not commit");
  model.move(-1);
  scene.settle();
  check(model.comicPlacement->atTop, "Fixture did not return to top");
  model.zoomComic(1);
  scene.afterDispatch();
  model.move(-1);
  scene.afterDispatch();
  check(model.comicPage == 1 && !model.comicReady, "Zoom left stale top-edge navigation eligible");
}

void fitReturnsToTop(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  book.paged();
  book.model->comicView.fit = PageFit::PAGE;
  SceneFixture scene(book);
  scene.settle();
  check(book.model->comicReady, "Fit-page fixture did not commit");
  book.model->fitComic();
  check(book.model->bookmark().anchor.fraction == 0, "F8 must retain the intended top while new geometry is pending");
  scene.settle();
  check(book.model->comicReady && book.model->comicPlacement->atTop && book.model->comicView.offsetY == 0,
        "Reader F8 fit-width must start at the page top instead of preserving the old fit-page center");
  book.model->move(1);
  scene.settle();
  check(book.model->comicView.offsetY == 2, "One cell-row pan after F8 must be relative to the fitted page top");
}

void textShortcutsStayInReadingViewport(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  book.paged();
  SceneFixture scene(book);
  scene.settle();
  ReadingModel::require(scene.chrome->pane.focus(), "Focus page shortcuts");
  for (const auto scalar : {U'+', U'=', U'-'}) {
    check(ReadingModel::require(scene.scene->input(*scene.app, TextInputEvent{scalar}), "Page zoom input"),
          "Existing character zoom shortcut was not consumed in the reading viewport");
    scene.settle();
  }
  check(book.model->comicView.zoomPercent == 125,
        "Character zoom shortcuts did not preserve their existing increments");
  scene.chrome->toggle(*scene.app);
  scene.settle();
  (void)ReadingModel::require(scene.scene->input(*scene.app, TextInputEvent{U'+'}), "Non-reading character input");
  check(book.model->comicView.zoomPercent == 125, "Page zoom shortcut escaped the reading focus scope");
  scene.chrome->toggle(*scene.app);
  scene.settle();
  book.model->comicPlacement->atBottom = false;
  book.model->comicReady = true;
  check(ReadingModel::require(scene.scene->input(*scene.app, TextInputEvent{U' '}), "Reading space input") &&
          book.model->pendingPan.y > 0,
        "Existing Space shortcut no longer scrolls the reading viewport");
}

void narrowContentsCommandsFocus(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  book.model->contents = true;
  SceneFixture scene(book);
  scene.settle();
  scene.chrome->showContents(*scene.app);
  check(ReadingModel::require(scene.app->router().focused(), "Contents focus lookup") ==
          Node<Widget>(scene.chrome->contentsPane.node()),
        "Fixture did not focus the full-page Contents view");
  scene.chrome->toggle(*scene.app);
  scene.settle();
  check(scene.chrome->commandsVisible() && !book.model->contents &&
          ReadingModel::require(scene.app->router().focused(), "Menu focus lookup") ==
            Node<Widget>(scene.chrome->menu.node()),
        "Narrow Contents -> Commands must focus the visible menu, never the hidden reading viewport");
  scene.chrome->toggle(*scene.app);
  scene.settle();
  check(!scene.chrome->commandsVisible() &&
          ReadingModel::require(scene.app->router().focused(), "Reading focus lookup") == scene.chrome->pane.node(),
        "Commands -> reading must preserve live focus without stopping the scene");
}

void idlePositionWrites(const std::filesystem::path &fixture) {
  StateDirectory state;
  ModelFixture book(fixture, state.path);
  book.paged();
  SceneFixture scene(book);
  scene.settle();
  const auto file = state.position();
  const auto sentinel = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24);
  std::filesystem::last_write_time(file, sentinel);
  for (unsigned turn = 0; turn != 8; ++turn)
    scene.afterDispatch();
  check(std::filesystem::last_write_time(file) == sentinel, "Idle observation replaced durable position state");
  book.model->move(1);
  scene.afterDispatch();
  check(std::filesystem::last_write_time(file) == sentinel, "Uncommitted pan rewrote the old durable position");
  scene.settle();
  check(std::filesystem::last_write_time(file) != sentinel, "A committed pan did not update durable position state");
  const auto moved = PositionStore(state.path).load(fixture);
  check(moved && moved->pageView.offsetY > 0, "Saved pan position does not reflect the committed page");
  std::filesystem::last_write_time(file, sentinel);
  for (unsigned turn = 0; turn != 8; ++turn)
    scene.afterDispatch();
  check(std::filesystem::last_write_time(file) == sentinel, "Unchanged post-pan observation repeated durable writes");
}

void searchContentsReopen(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  book.model->contents = true;
  const auto origin = book.model->bookmark();
  {
    SceneFixture scene(book);
    scene.settle();
    check(book.model->fullPageContents(), "Fixture requires narrow full-page contents");
    scene.search->show();
    scene.search->checkpoint();
    check(!book.model->contents && book.model->searchOriginContents,
          "Search did not checkpoint its original Contents mode");
  }
  {
    SceneFixture scene(book);
    scene.settle();
    scene.search->resume();
    check(scene.search->input(KeyEvent{.key = InputKey::ESCAPE}), "Resumed search did not consume Escape");
    check(book.model->fullPageContents(), "Search cancellation after reopen lost original Contents mode");
    check(book.model->pendingReveal && std::visit(
                                         [](const auto &position) {
                                           return position.block.value - 1;
                                         },
                                         book.model->pendingReveal->position) == origin.anchor.block,
          "Search cancellation after reopen lost the original block bookmark");
  }
}

void navigation(const std::filesystem::path &fixture) {
  auto root = ReadingModel::require(SourceBudget::create({.maxBytes = 64 * 1024 * 1024}), "fixture budget");
  auto raster =
    std::make_shared<RasterContext>(ReadingModel::require(RasterContext::create({.budget = root}), "fixture raster"));
  ReaderOptions options;
  options.book = fixture;
  options.state = false;
  options.syntax.mode = SyntaxMode::OFF;
  ReadingModel model(options, root, raster);
  auto pages = std::make_shared<ColdPages>();
  model.comic = pages;
  model.comicPage = 1;
  model.pageSource = ReadingModel::require(createPortalsPage(pages, 1, root, raster), "fixture page source");
  model.preference.images = true;
  model.comicCell = {8, 16};
  model.comicPlacement = ImageViewportPlacement{
    .originalExtent = {100, 1000}, .scaledExtent = {100, 1000}, .crop = {0, 400, 100, 200}, .pan = {0, 400}};
  model.comicReady = true;

  model.move(-1);
  check(model.comicPage == 1 && model.pendingPan.y == -16 && !model.comicReady,
        "Up must pan one cell row within a committed page");
  model.move(-1);
  check(model.comicPage == 1 && model.pendingPan.y == -16,
        "Queued repeated navigation must not pan or flip an unprepared page");

  model.pendingPan = {};
  model.comicPlacement->atTop = true;
  model.comicReady = true;
  model.move(-1);
  check(model.comicPage == 0 && model.pendingComicFraction == 1 && !model.comicReady,
        "Up at a proven top must enter the previous page at its bottom");
  model.move(-1);
  check(model.comicPage == 0 && model.pendingComicFraction == 1,
        "A loading previous page must not be skipped by queued Up events");

  model.edge(true);
  check(model.comicPage == 2 && !model.comicReady && !model.pendingComicFraction,
        "End must select the final page at its beginning");
  model.move(-1);
  check(model.comicPage == 2, "Up before final-page geometry commits must not flip pages");
  model.comicReady = true;
  model.comicPlacement->atTop = true;
  model.move(-1);
  check(model.comicPage == 1 && model.pendingComicFraction == 1,
        "Up from the final page's committed top must restore the previous bottom");

  model.preference.images = false;
  const auto page = model.comicPage;
  model.move(0);
  check(model.comicPage == page, "A zero delta must not navigate with hidden images");
  check(pages->renders == 0, "Cold source creation and domain navigation must not decode");

  const auto resource = model.sdk->source()->resource();
  try {
    model.open(fixture.parent_path() / "nonexistent-reader-host-fixture.fb2");
    check(false, "Missing input unexpectedly opened");
  } catch (const ReaderError &) {
    check(model.sdk->source()->resource() == resource && model.comic == pages,
          "Failed explicit loading must preserve the previously readable book");
  }
}
} // namespace

int main(int argc, char **argv) {
  try {
    check(argc == 2, "Expected the original demo FB2 fixture path");
    requestedTextColumns();
    managedRunnerFailures();
    std::cout << "Cold navigation\n";
    navigation(argv[1]);
    invalidSavedByteDoesNotBlockOpening();
    std::cout << "Scene page intents\n";
    scenePageIntents(argv[1]);
    std::cout << "Fit returns to top\n";
    fitReturnsToTop(argv[1]);
    std::cout << "Scoped character shortcuts\n";
    textShortcutsStayInReadingViewport(argv[1]);
    std::cout << "Narrow contents commands focus\n";
    narrowContentsCommandsFocus(argv[1]);
    std::cout << "Idle position writes\n";
    idlePositionWrites(argv[1]);
    std::cout << "Search contents reopen\n";
    searchContentsReopen(argv[1]);
    std::cout << "Reader SDK host navigation checks passed.\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}