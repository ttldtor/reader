// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

// Exercise the private domain controller without exporting a production testing API.
// Link the same dependencies as reader_app, but compile app.cpp only through this test.
#include "../src/ui/app.cpp"
#include "../src/ui/reader_raster_profile.hpp"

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
  check(reopenForGeometryChange(geometry), "A restored startup geometry change must reopen");
  auto startup = geometry;
  startup.restoration_code = 71;
  check(!reopenForGeometryChange(startup), "Startup restoration failure must prohibit a silent reopen");
  startup = geometry;
  startup.native_code = 9;
  check(!reopenForGeometryChange(startup), "Native failure must not be hidden by a geometry classification");
  startup = geometry;
  startup.kind = TerminalErrorKind::SYSTEM;
  check(!reopenForGeometryChange(startup), "Other startup failures must remain terminal errors");
  startup = geometry;
  startup.protocol_issue = TerminalProtocolIssue::NONE;
  check(!reopenForGeometryChange(startup), "Other protocol failures must not reopen");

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

// Observe real writer bytes outside complete SIXEL/CSI envelopes. Cell glyphs
// and erase commands erase graphics under the qualified native profile.
class RasterUpdateCapture final : public FrameOutput {
public:
  std::size_t cellWrites{}, images{};

  std::expected<void, TerminalError> submit(std::string bytes) override {
    check(pending_.empty(), "Native raster oracle received overlapping output");
    pending_ = std::move(bytes);
    return {};
  }

  TerminalWrite flush(TerminalDeadline, std::stop_token stop) override {
    if (stop.stop_requested())
      return {TerminalStatus::STOPPED, 0, pending_.size(), {}};
    auto bytes = std::string_view(pending_);
    while (!bytes.empty()) {
      if (bytes.starts_with("\x1bP")) {
        const auto end = bytes.find("\x1b\\");
        check(end != std::string_view::npos, "Native raster oracle received a partial SIXEL envelope");
        ++images;
        bytes.remove_prefix(end + 2);
      } else if (bytes.starts_with("\x1b[")) {
        std::size_t end = 2;
        while (end < bytes.size() && !(bytes[end] >= '@' && bytes[end] <= '~'))
          ++end;
        check(end < bytes.size(), "Native raster oracle received a partial CSI envelope");
        if (bytes[end] == 'J' || bytes[end] == 'K' || bytes[end] == 'X')
          ++cellWrites;
        bytes.remove_prefix(end + 1);
      } else {
        check(bytes.front() != '\x1b', "Native raster oracle received an unknown escape");
        if (static_cast<unsigned char>(bytes.front()) >= ' ')
          ++cellWrites;
        bytes.remove_prefix(1);
      }
    }
    const auto count = pending_.size();
    pending_.clear();
    return {TerminalStatus::PROGRESS, count, 0, {}};
  }

private:
  std::string pending_;
};

void nativeRasterUpdates() {
  auto resources = ReadingModel::require(RasterContext::create(), "native raster resources");
  const RasterPaintGeometry geometry{{2, 3}, 1, RasterGeometryProvenance::EXPLICIT_OVERRIDE, resources.domainId()};
  const auto viewport = ReadingModel::require(CellRect::from({}, {6, 4}), "native raster viewport");
  auto domain = ReadingModel::require(RasterPreparationDomain::create(), "native raster preparation");
  const auto image = [&](std::uint8_t color) {
    auto buffer = ReadingModel::require(resources.makeBuffer({5, 7}), "native raster pixels");
    std::ranges::fill(buffer.pixels(), color);
    return ReadingModel::require(std::move(buffer).seal(), "native raster image");
  };
  const auto first = image(64), second = image(192);

  for (const bool conservative : {true, false}) {
    RasterUpdateCapture output;
    SceneFrameWriterOptions options;
    auto renderer = ReadingModel::require(reader::detail::configureReaderRaster(options, {12, 12}), "Reader encoder");
    check(renderer->profile() == options.profile, "Reader encoder/writer qualifications diverged");
    check(!options.profile.opaque_raster_updates, "Reader keyed graphics require conservative cleanup");
    if (!conservative) {
      options.profile.opaque_raster_updates = true;
      renderer = ReadingModel::require(createSixelRenderer(options.profile, {{12, 12}}), "opaque control encoder");
    }
    options.geometry = geometry;
    options.preparation = domain;
    options.output_capacity_bytes = options.limits.max_output_bytes;
    const SceneStamp stamp{1, 1, 1, options.profile.capability_revision, options.profile.identity};
    const auto prepared = [&](RasterImage tile) {
      auto scene = ReadingModel::require(SceneFrame::from({6, 4}, {}, geometry, stamp), "native raster scene");
      // Odd final band and non-cell-aligned margins exercise transparent padding.
      ReadingModel::require(
        scene.submit(RasterCommand{std::move(tile), {0, 0, 5, 7}, {3, 1, 5, 7}, {4, 2, 3, 5}, viewport, geometry}),
        "native raster command");
      return ReadingModel::require(
        prepareSceneOutput(ReadingModel::require(prepareSceneFrame(scene), "native raster composition"), renderer,
                           domain),
        "native raster encoding");
    };
    SceneFrameWriter writer(output, options);
    ReadingModel::require(writer.submit(prepared(first), stamp), "native raster baseline");
    check(writer.flush(TerminalDeadline::max()).status == TerminalStatus::PROGRESS, "Native baseline did not flush");
    const auto writes = output.cellWrites, images = output.images;
    ReadingModel::require(writer.submit(prepared(second), stamp), "native raster replacement");
    check(writer.flush(TerminalDeadline::max()).status == TerminalStatus::PROGRESS, "Native replacement did not flush");
    check(output.images > images, "Changed Reader tile did not produce real SIXEL");
    check(conservative ? output.cellWrites > writes : output.cellWrites == writes,
          "Reader must erase prior graphics; the explicit opaque control may omit cleanup");

    auto mismatched = options;
    mismatched.profile.opaque_raster_updates = !options.profile.opaque_raster_updates;
    RasterUpdateCapture rejectedOutput;
    SceneFrameWriter incompatible(rejectedOutput, mismatched);
    const auto rejected = incompatible.submit(prepared(second), stamp);
    check(!rejected && rejected.error().kind == SceneWriterErrorKind::STALE_SCENE,
          "A mismatched renderer/writer qualification must reject the prepared output");
  }
}

void nativeRasterPaletteWorkBudget() {
  const CanvasPixelSize screen{1920, 1080};
  const auto options = reader::detail::readerRasterOptions(screen);
  check(options.exact_color_count >= 8, "All four built-in theme pairs must be retained");

  SceneFrameWriterOptions writer;
  auto renderer = ReadingModel::require(reader::detail::createReaderRaster(writer, options), "palette encoder");
  auto context = ReadingModel::require(RasterContext::create(), "large raster context");
  auto buffer = ReadingModel::require(context.makeBuffer({1920, 1080}), "large raster pixels");

  for (std::size_t offset = 0; offset < buffer.pixels().size(); offset += 3) {
    buffer.pixels()[offset] = 46;
    buffer.pixels()[offset + 1] = 52;
    buffer.pixels()[offset + 2] = 64;
  }

  auto image = ReadingModel::require(std::move(buffer).seal(), "large raster seal");
  const auto viewport = ReadingModel::require(CellRect::from({}, {1920, 1080}), "large raster viewport");
  const RasterPaintGeometry geometry{{1, 1}, 1, RasterGeometryProvenance::EXPLICIT_OVERRIDE, context.domainId()};
  const RasterCommand command{image, {0, 0, 1920, 1080}, {0, 0, 1920, 1080}, {0, 0, 1920, 1080}, viewport, geometry};
  auto withoutAnchors = options;
  withoutAnchors.exact_color_count = 0;
  const auto previous = reader::detail::readerRasterPreparationLimits(screen, {}, withoutAnchors);
  const auto current = reader::detail::readerRasterPreparationLimits(screen, {}, options);
  check(current.max_encoded_bytes == previous.max_encoded_bytes &&
          current.max_scratch_bytes == previous.max_scratch_bytes,
        "Palette work accounting must not increase memory limits");

  {
    RasterPreparation preparation(previous);
    auto exact = ReadingModel::require(createSixelRenderer(writer.profile, options), "two-pass control");
    const auto rejected = exact->prepare(command, preparation, {});
    check(!rejected && rejected.error().kind == SceneWriterErrorKind::WORK_LIMIT,
          "Previous allowance must expose the tall-image anchor-work regression");
  }

  {
    RasterPreparation preparation(current);
    const auto encoded = renderer->prepare(command, preparation, {});
    check(encoded.has_value(), "Derived palette-work allowance must encode the same tall image");

    // One node buffer and the final payload fit. A staging block cannot
    // coexist with both, so this also exercises the exact-size retry.
    auto tight = current;
    tight.max_allocations = 2;
    RasterPreparation constrained(tight);
    const auto fallback = renderer->prepare(command, constrained, {});

    check(fallback && std::ranges::equal(fallback->bytes(), encoded->bytes()),
          "Constrained SIXEL output differs from the fast path");

    auto referenceOptions = options;
    referenceOptions.work_reservation_units = 1;
    auto reference = ReadingModel::require(createSixelRenderer(writer.profile, referenceOptions), "reference encoder");
    RasterPreparation baseline(current);
    const auto exact = reference->prepare(command, baseline, {});

    check(exact && std::ranges::equal(exact->bytes(), encoded->bytes()), "SIXEL staging changed output bytes");

    std::stop_source cancelled;
    cancelled.request_stop();
    RasterPreparation stopped(current);
    const auto result = renderer->prepare(command, stopped, cancelled.get_token());

    check(!result && result.error().kind == SceneWriterErrorKind::CANCELLED, "Cancelled SIXEL must stay cancelled");
  }

  bool overflowRejected = false;
  try {
    (void)reader::detail::readerRasterPreparationLimits(
      {std::numeric_limits<std::int32_t>::max(), std::numeric_limits<std::int32_t>::max()}, {}, options);
  } catch (const ReaderError &error) {
    overflowRejected = error.code == ErrorCode::LIMIT_EXCEEDED;
  }
  check(overflowRejected, "Work estimate overflow must be rejected before admission");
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
  explicit SolidPages(BookFormat format = BookFormat::CBZ, int height = 1000) : format_(format), height_(height) {
  }

  mutable bool fail{};

  const std::filesystem::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  BookFormat format() const noexcept override {
    return format_;
  }

  std::span<const PageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return 11;
  }

  std::shared_ptr<const RgbImage> renderPage(std::size_t, const Limits &, const PagePixelAdmission &admit,
                                             std::stop_token) const override {
    if (fail)
      throw ReaderError(ErrorCode::IO_ERROR, "Synthetic PDF decode failure");
    admit(static_cast<std::size_t>(100) * height_ * 3);
    auto result = std::make_shared<RgbImage>();
    result->size = {100, height_};
    result->pixels.resize(static_cast<std::size_t>(100) * height_ * 3);
    return result;
  }

private:
  BookFormat format_;
  int height_;
  std::filesystem::path path_{"solid.cbz"};
  std::string title_{"Solid pages"};
  std::vector<PageInfo> pages_{{"first.png", 1}, {"second.png", 1}, {"last.png", 1}};
};

class Executor final : public BackgroundExecutor {
public:
  std::shared_ptr<BackgroundJob> job;
  std::uint64_t epoch{};
  unsigned submissions{};
  bool reject{};

  std::expected<BackgroundTicket, BackgroundError> submit(std::unique_ptr<BackgroundJob> &input) override {
    ++submissions;
    if (reject)
      return std::unexpected(BackgroundError::NO_MEMORY);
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
               std::optional<int> columns = {}, std::optional<ThemeMode> theme = {}, bool stateEnabled = true,
               SyntaxMode syntax = SyntaxMode::OFF) {
    root = ReadingModel::require(
      SourceBudget::create({.maxBytes = 128 * 1024 * 1024, .maxConsumers = READER_SOURCE_CONSUMERS}), "fixture budget");
    raster =
      std::make_shared<RasterContext>(ReadingModel::require(RasterContext::create({.budget = root}), "fixture raster"));
    ReaderOptions options;
    options.book = fixture;
    options.columns = columns;
    options.state = stateEnabled && !state.empty();
    options.stateDirectory = state;
    options.theme = theme;
    options.syntax.mode = syntax;
    model = std::make_shared<ReadingModel>(options, root, raster);
  }

  void paged(BookFormat format = BookFormat::CBZ) {
    model->comic = std::make_shared<SolidPages>(format);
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
  std::shared_ptr<BoundedSearch> boundedSearch;
  std::unique_ptr<ReaderScene> scene;
  std::int32_t boundedWidth{}, readingWidth{};
  CellSize size{80, 24};
  std::string imageGeometry;
  ui::Ref<Button> settingsFirst, settingsDisabled, settingsSecond, settingsLast, settingsClose;
  ui::Ref<ScrollArea> settingsScroll;
  unsigned settingsActivations{};

  explicit SceneFixture(ModelFixture &fixture, ReaderKeymap *keys = nullptr,
                        std::function<void(std::string_view)> command = {}, bool withChoosers = false,
                        bool withInfo = false, bool withSettings = false)
      : book(fixture) {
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
    // This synthetic scene does not mount file mutation handlers.
    chrome->serviceFileMutation = [] {
    };
    chrome->pane.csv = std::make_shared<CsvTableController>(book.root, executor);
    chrome->pane.csv->attach(*app);
    chrome->menuActions.push_back(actions.action("fixture", ui::Action{{.caption = "Fixture command"}, [] {
                                                                       }}));
    search = std::make_shared<BookSearch>(book.model, chrome);
    search->attach(*managed, *app);
    boundedSearch = std::make_shared<BoundedSearch>(book.model, chrome);
    boundedSearch->attach(*managed, *app);
    const auto pane = chrome->pane;
    pane.csv->statusLabel = pane.status;
    auto body = ui::vbox(
      ui::vbox(
        chrome->cardContainer,
        ui::mixedDocument(chrome->cardText, book.model->cardTextSdk->source(), book.model->cardTextSdk->revision()),
        ui::mixedDocument(chrome->cardCover, book.model->cardCoverSdk->source(), book.model->cardCoverSdk->revision()),
        ui::label(chrome->cardStatus, "fixture details"))
        .visible(false),
      ui::findBar(search->bar, search->source(), BookSearchProjection{}, "", search->configuration()).visible(false),
      ui::findBar(boundedSearch->bar, pane.bounded, "", boundedSearch->configuration()).visible(false),
      ui::hbox(
        ui::vbox(chrome->commandContainer,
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
        ui::vbox(
          pane.body,
          ui::overlay(ui::mixedDocument(pane.text, book.model->sdk->source(), book.model->sdk->revision(), READING_VIEW)
                        .maxWidth(book.model->readingMaximumWidth())
                        .flex(1)
                        .visible(!book.model->textFile && !book.model->csv && !book.model->comic),
                      ui::viewer(pane.bounded, book.model->boundedDocumentSource(),
                                 bounded_ui::viewConfig(
                                   book.model->pageLayout,
                                   book.model->textFile ? std::optional(book.model->textFile->requestedEncoding())
                                                        : std::optional<TextEncoding>{},
                                   book.model->boundedLanguage, book.model->document->format == BookFormat::SOURCE,
                                   book.model->boundedCodeProfile, book.model->sourceWrapEnabled()))
                        .maxWidth(book.model->boundedMaximumWidth())
                        .flex(1)
                        .visible(static_cast<bool>(book.model->textFile)),
                      ui::imageViewport(pane.image, book.model->pageSource)
                        .flex(1)
                        .visible(!book.model->textFile && static_cast<bool>(book.model->comic)),
                      pane.csv->describe().visible(static_cast<bool>(book.model->csv)),
                      ui::custom<ReadingDivider>(pane.divider).width(1).flexY(1).visible(false))
            .horizontalAlign(LayoutAlign::CENTER)
            .verticalAlign(LayoutAlign::CENTER)
            .flex(1),
          ui::label(pane.status, "fixture")
            .framed(FrameOptions{.sides = {.top = true, .right = false, .bottom = false, .left = false}})
            .height(2))
          .flex(1)
          .framed(chrome->readingFrame, "rounded"))
        .flex(1));
    if (withChoosers) {
      FileDialogOptions chooserOptions;
      chooserOptions.initialDirectory = fixture.model->document->source.parent_path();
      auto folderOptions = chooserOptions;
      folderOptions.mode = FileDialogMode::SELECT_DIRECTORY;
      ReadingModel::require(ui::mount(*managed, ui::overlayHost(std::move(body),
                                                                ui::fileDialog(chrome->bookChooser, chooserOptions,
                                                                               [](FileDialogResult) {
                                                                               }),
                                                                ui::fileDialog(chrome->folderChooser, folderOptions,
                                                                               [](FileDialogResult) {
                                                                               }))),
                            "fixture chooser layers");
    } else if (withSettings) {
      ReadingModel::require(
        ui::mount(*managed,
                  ui::overlayHost(std::move(body),
                                  ui::dialog(chrome->settingsDialog, "Settings",
                                             ui::vbox(ui::scrollArea(settingsScroll,
                                                                     ui::vbox(ui::label("Settings heading"),
                                                                              ui::button("First",
                                                                                         [this] {
                                                                                           ++settingsActivations;
                                                                                         })
                                                                                .reference(settingsFirst),
                                                                              ui::button("Disabled",
                                                                                         [] {
                                                                                         })
                                                                                .enabled(false)
                                                                                .reference(settingsDisabled),
                                                                              ui::label("Not a control"),
                                                                              ui::button("Second",
                                                                                         [this] {
                                                                                           ++settingsActivations;
                                                                                         })
                                                                                .reference(settingsSecond),
                                                                              ui::label("Long settings section")
                                                                                .height(20),
                                                                              ui::button("Last",
                                                                                         [this] {
                                                                                           ++settingsActivations;
                                                                                         })
                                                                                .reference(settingsLast)),
                                                                     {.horizontal = ScrollBarPolicy::NEVER,
                                                                      .vertical = ScrollBarPolicy::AUTO,
                                                                      .focusable = false})
                                                        .height(6),
                                                      ui::button("Close",
                                                                 [this] {
                                                                   chrome->closeSettings();
                                                                 })
                                                        .reference(settingsClose))),
                                  ui::dialog(chrome->documentInfo, "Nested dialog",
                                             ui::vbox(ui::lineEdit(chrome->documentInfoPath, "readonly",
                                                                   ui::LineEditConfig{.options = {.readOnly = true}}),
                                                      ui::button("Close nested",
                                                                 [] {
                                                                 }))))),
        "fixture Settings layer");
      chrome->settingsOptions = {{SettingKey::THEME, settingsFirst, {}},
                                 {SettingKey::KEYMAP, settingsDisabled, {}},
                                 {SettingKey::PAGES, settingsSecond, {}},
                                 {SettingKey::SOURCE_WIDTH, settingsLast, {}}};
    } else if (withInfo) {
      ReadingModel::require(
        ui::mount(*managed,
                  ui::overlayHost(std::move(body),
                                  ui::dialog(chrome->documentInfo, "Document info",
                                             ui::vbox(ui::lineEdit(chrome->documentInfoPath, "long readonly path",
                                                                   ui::LineEditConfig{.options = {.readOnly = true}}),
                                                      ui::button("Close",
                                                                 [] {
                                                                 }))),
                                  documentLinksDialog(chrome))),
        "fixture document information layers");
    } else {
      ReadingModel::require(ui::mount(*managed, std::move(body)), "fixture widgets");
    }
    scene = std::make_unique<ReaderScene>(
      *managed, pane, book.model, chrome, search, boundedSearch,
      [] {
      },
      PixelSize{1, 2},
      [] {
      },
      keys, std::move(command));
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
      if (book.model->textFile) {
        boundedWidth = ReadingModel::require(snapshot->geometry(chrome->pane.bounded.node()), "fixture source geometry")
                         .geometry.surface.size()
                         .width;
      }
      if (!book.model->textFile)
        readingWidth = ReadingModel::require(snapshot->geometry(chrome->pane.text.node()), "fixture reading geometry")
                         .geometry.surface.size()
                         .width;
      const auto image = ReadingModel::require(snapshot->geometry(chrome->pane.image.node()), "fixture image geometry");
      imageGeometry = std::format(
        "visible={}, valid={}, local={}x{}, surface={}x{}, clip={}x{}", image.visible, image.geometry.valid,
        image.geometry.local.size().width, image.geometry.local.size().height, image.geometry.surface.size().width,
        image.geometry.surface.size().height, image.geometry.clip.size().width, image.geometry.clip.size().height);
      const auto prepared = scene->prepareViews(*app, *snapshot);

      if (!prepared)
        throw ReaderError(ErrorCode::IO_ERROR, "fixture views (TreeError " +
                                                 std::to_string(static_cast<int>(prepared.error())) + ") " +
                                                 (book.model->csv ? chrome->pane.csv->status() : ""));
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

class ThemePaintCapture final : public PaintContext {
public:
  std::vector<std::pair<std::string, CellStyle>> runs;

  std::expected<void, TreeError> submit(std::span<const RenderCommand> commands) override {
    for (const auto &command : commands) {
      if (const auto *text = std::get_if<TextCommand>(&command)) {
        runs.emplace_back(std::string(text->text.bytes()), text->style);
      }
    }

    return {};
  }

  bool contains(std::string_view text) const {
    return std::ranges::any_of(runs, [&](const auto &run) {
      return run.first.find(text) != std::string::npos;
    });
  }
};

void pendingThemeFrame() {
  StateDirectory fixture;
  const auto file = fixture.path / "theme.txt";
  {
    std::ofstream output(file);
    for (unsigned index = 0; index != 40; ++index)
      output << "THEME CONTENT paragraph " << index << ". Original text for a retained reading mark.\n\n";
  }

  ModelFixture book(file);
  SceneFixture scene(book);
  ReadingModel::require(scene.managed->theme(readerStyleSheet(book.model->palette)), "fixture dark theme");
  ReadingModel::require(scene.chrome->pane.text.focus(), "fixture document focus");
  scene.settle();
  ReadingModel::require(scrollMixedDocument(*scene.managed, scene.chrome->pane.text.node(), 3), "fixture scroll");
  scene.settle();

  const auto before = ReadingModel::require(mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()),
                                            "fixture committed mark");
  check(before.anchor && !before.preparing, "Theme fixture must have an accepted frame");
  const auto paint = [&] {
    ThemePaintCapture capture;
    ReadingModel::require(scene.app->tree().frame([&] {
      ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.text.node(), capture), "fixture text paint");
    }),
                          "fixture paint frame");
    return capture;
  };
  check(paint().contains("THEME CONTENT"), "Theme fixture did not paint its accepted text");

  book.model->themeMode = ThemeMode::LIGHT;
  book.model->palette = resolveReaderTheme(ThemeMode::LIGHT);
  ReadingModel::require(scene.managed->theme(readerStyleSheet(book.model->palette)), "fixture light theme");
  // pump() prepares activities but deliberately does not run the queued worker.
  scene.pump();
  check(!paint().contains("THEME CONTENT"), "Theme transition painted an accepted frame from the old palette");
  check(scene.app->router().focused() == scene.chrome->pane.text.node(), "Theme transition moved keyboard focus");

  scene.settle();
  const auto after = ReadingModel::require(mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()),
                                           "fixture replacement mark");
  check(after.anchor && after.anchor->position == before.anchor->position, "Theme transition moved the reading mark");
  const auto fresh = paint();
  check(fresh.contains("THEME CONTENT"), "Replacement theme did not publish its text");
  for (const auto &[text, style] : fresh.runs) {
    if (text.find("THEME CONTENT") != std::string::npos)
      check(style.foreground == book.model->palette.foreground && style.background == book.model->palette.background,
            "Replacement frame retained old body colors");
  }
}

void themePreferences(const std::filesystem::path &book) {
  StateDirectory fixture;
  ThemePreferenceStore preferences(fixture.path);
  preferences.save(ThemeMode::LIGHT);
  const auto file = fixture.path / "preferences.xml";
  const auto savedAt = std::filesystem::last_write_time(file);

  {
    ModelFixture restored(book, fixture.path);
    check(restored.model->themeMode == ThemeMode::LIGHT, "Saved theme must override AUTO");
    check(restored.model->palette == resolveReaderTheme(ThemeMode::LIGHT), "Restored palette disagrees with mode");
    check(restored.model->sdk->presentation().palette == restored.model->palette,
          "Opening the book must capture the chosen palette");
    restored.model->open(book);
    check(restored.model->themeMode == ThemeMode::LIGHT, "Opening another book must preserve the global theme");
  }
  {
    ModelFixture overridden(book, fixture.path, {}, ThemeMode::DARK);
    check(overridden.model->themeMode == ThemeMode::DARK, "CLI override must beat saved theme");
    check(std::filesystem::last_write_time(file) == savedAt, "CLI override must not rewrite saved preference");
    check(preferences.load() == ThemeMode::LIGHT, "CLI override is session-only");
  }
  {
    ModelFixture changed(book, fixture.path);
    SceneFixture scene(changed);
    changed.model->themeMode = ThemeMode::DARK;
    changed.model->pendingThemeSave = true;
    scene.scene->stop(*scene.app);
    check(preferences.load() == ThemeMode::DARK, "Shutdown before afterDispatch must preserve the accepted theme");
  }
  {
    std::ofstream output(file, std::ios::trunc);
    output << "not preference XML";
  }
  {
    ModelFixture disabled(book, fixture.path, {}, {}, false);
    check(disabled.model->themeMode == ThemeMode::AUTO && disabled.model->notice.empty(),
          "No-state must not read malformed preferences");
    disabled.model->themeMode = ThemeMode::DARK;
    disabled.model->pendingThemeSave = true;
    disabled.model->saveThemePreference();
    std::ifstream input(file);
    const std::string bytes((std::istreambuf_iterator<char>(input)), {});
    check(bytes == "not preference XML", "No-state must not write theme preferences");
  }
  {
    ModelFixture malformed(book, fixture.path);
    check(malformed.model->themeMode == ThemeMode::AUTO &&
            malformed.model->notice.starts_with("Theme preference ignored:"),
          "Malformed preference must warn and fall back to AUTO");
  }
  check(nextThemeMode(ThemeMode::AUTO) == ThemeMode::LIGHT && nextThemeMode(ThemeMode::LIGHT) == ThemeMode::PAPER &&
          nextThemeMode(ThemeMode::PAPER) == ThemeMode::DARK && nextThemeMode(ThemeMode::DARK) == ThemeMode::MIDNIGHT &&
          nextThemeMode(ThemeMode::MIDNIGHT) == ThemeMode::AUTO,
        "Theme cycle must return to AUTO");
}

void pageLayoutPreferences(const std::filesystem::path &fixture) {
  StateDirectory state;
  PageLayoutPreferenceStore store(state.path);
  store.save(PageLayout::TWO_PAGES);

  {
    ModelFixture book(fixture, state.path);
    check(book.model->pageLayout == PageLayout::TWO_PAGES, "Saved layout must be restored globally");
    book.model->open(fixture);
    check(book.model->pageLayout == PageLayout::TWO_PAGES, "Opening a book must retain the requested layout");
    book.model->selectPageLayout(PageLayout::ONE_PAGE);
    check(store.load() == PageLayout::ONE_PAGE, "Settings must persist the accepted layout immediately");
  }
  {
    ModelFixture disabled(fixture, state.path, {}, {}, false);
    check(disabled.model->pageLayout == PageLayout::ONE_PAGE, "No-state must not load a saved layout");
    disabled.model->selectPageLayout(PageLayout::TWO_PAGES);
    check(store.load() == PageLayout::ONE_PAGE, "No-state must not overwrite saved layout");
  }
  {
    const auto file = state.path / "layout-selection.xml";
    std::ofstream(file, std::ios::trunc) << "invalid layout";
    ModelFixture malformed(fixture, state.path);
    check(malformed.model->pageLayout == PageLayout::ONE_PAGE &&
            malformed.model->notice.find("Reading layout preference ignored:") != std::string::npos,
          "Malformed saved layout must warn and fall back to one page");
  }
}

void fixedSpreadNavigation(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  auto pages = std::make_shared<ColdPages>();
  auto &model = *book.model;
  model.comic = pages;
  model.comicPage = 1;
  model.preference.images = true;
  model.pageLayout = PageLayout::TWO_PAGES;
  model.comicFraction = 0.4;
  model.rebindFixedSpread(true);
  check(model.displayedPage(model.comicPage) == 0 && model.bookmark().anchor.block == 1 &&
          model.pendingComicFraction == 0.4,
        "Spread creation must retain the exact active right page and logical progress");
  model.turnFixedPage(1);
  check(model.comicPage == 2 && model.displayedPage(model.comicPage) == 2,
        "Next spread must select the odd terminal page without dropping it");
  const auto lastSource = model.pageSource;
  model.turnFixedPage(1);
  check(model.comicPage == 2 && model.pageSource == lastSource,
        "Next on the final spread must preserve its source and active page");
  model.turnFixedPage(-1);
  check(model.comicPage == 0, "Previous spread must move to the adjacent pair");
  const auto firstSource = model.pageSource;
  model.turnFixedPage(-1);
  check(model.comicPage == 0 && model.pageSource == firstSource, "Previous on the first spread must be a no-op");
  check(pages->renders == 0, "Spread selection and page navigation must remain cold");
}

void fixedSpreadResize(const std::filesystem::path &fixture) {
  for (const auto format : {BookFormat::PDF, BookFormat::DJVU, BookFormat::CBZ}) {
    for (const auto theme : {ThemeMode::DARK, ThemeMode::LIGHT}) {
      ModelFixture book(fixture, {}, {}, theme);
      book.paged(format);
      book.model->selectPageLayout(PageLayout::TWO_PAGES);
      SceneFixture scene(book);
      scene.size = {48, 24};
      scene.settle();
      auto &model = *book.model;
      check(!model.fixedSpreadActive && model.pageLayout == PageLayout::TWO_PAGES && model.comicPage == 1,
            "A narrow initial window must retain the request and active right page in single-page mode");
      check(model.comicPlacement && model.comicPlacement->originalExtent.width == 100,
            "Narrow fallback must actually prepare one original page");
      model.move(8);
      scene.settle();
      const auto fraction = model.bookmark().anchor.fraction;
      check(fraction > 0, "Resize fixture must start below the original page top");

      scene.size = {100, 24};
      scene.settle();
      check(model.fixedSpreadActive && model.comicPage == 1 && model.comicReady && model.comicPlacement &&
              model.comicPlacement->originalExtent.width == 224,
            "Widening must atomically prepare both adjacent pages while retaining the active right page");
      check(std::abs(model.bookmark().anchor.fraction - fraction) < 0.02,
            "Widening must retain the logical vertical reading position");

      const auto previous = model.pageSource->resource();
      model.themeMode = theme == ThemeMode::DARK ? ThemeMode::LIGHT : ThemeMode::DARK;
      model.palette = resolveReaderTheme(model.themeMode);
      scene.settle();
      check(model.pageSource->resource() != previous && model.pageSourceBackground == model.palette.background &&
              model.comicPage == 1 && model.comicReady,
            "Changing the palette must replace spread gutter pixels without changing the active page");

      scene.size = {48, 24};
      scene.settle();
      check(!model.fixedSpreadActive && model.pageLayout == PageLayout::TWO_PAGES && model.comicPage == 1 &&
              model.comicPlacement && model.comicPlacement->originalExtent.width == 100,
            "Narrowing must return to the exact active page without forgetting Two pages");
      check(std::abs(model.bookmark().anchor.fraction - fraction) < 0.02,
            "Narrowing must retain logical reading progress");
      scene.size = {100, 24};
      scene.settle();
      model.turnFixedPage(1);
      scene.settle();
      check(model.comicPage == 2 && model.fixedSpreadActive && model.comicReady && model.comicPlacement &&
              model.comicPlacement->originalExtent.width == 224,
            "An odd final page must remain readable with a reserved blank right slot");
      model.selectPageLayout(PageLayout::ONE_PAGE);
      scene.settle();
      check(model.comicPage == 2 && !model.fixedSpreadActive && model.comicReady,
            "Changing layout must preserve the exact selected terminal page");
    }
  }
}

void fixedSpreadZeroRangeAnchor(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  book.paged(BookFormat::PDF);
  auto &model = *book.model;
  model.comic = std::make_shared<SolidPages>(BookFormat::PDF, 100);
  model.pageSource =
    ReadingModel::require(createPortalsPage(model.comic, model.comicPage, book.root, book.raster), "Short page source");
  SceneFixture scene(book);
  scene.size = {80, 32};
  scene.settle();
  const auto panRange = [&] {
    check(model.comicPlacement.has_value(), "Short page has no accepted placement");
    return model.comicPlacement->scaledExtent.height - model.comicPlacement->crop.height;
  };
  check(panRange() > 0, "One-page FIT_WIDTH fixture must have vertical overflow");
  model.move(std::max<std::int64_t>(1, panRange() / (2 * model.comicCell.height)));
  scene.settle();
  const auto fraction = model.bookmark().anchor.fraction;
  check(fraction > 0.3 && fraction < 0.7, "Short page must begin near its middle after actual pan");

  model.selectPageLayout(PageLayout::TWO_PAGES);
  scene.settle();
  check(model.fixedSpreadActive && panRange() == 0 && model.comicReady && !model.pendingComicFraction,
        "A fully visible spread must finish preparation without waiting for an impossible pan");
  check(model.bookmark().anchor.block == 1 && model.bookmark().anchor.fraction == fraction,
        "A zero-range spread must preserve the exact active page and its logical fraction");
  model.selectPageLayout(PageLayout::ONE_PAGE);
  scene.settle();
  check(panRange() > 0 && model.comicReady && std::abs(model.bookmark().anchor.fraction - fraction) < 0.03,
        "Returning from a whole visible spread must restore the prior one-page pan");

  model.selectPageLayout(PageLayout::TWO_PAGES);
  scene.settle();
  check(panRange() == 0, "Resize regression must pass through a zero-range spread");
  scene.size = {48, 14};
  scene.settle();
  check(!model.fixedSpreadActive && panRange() > 0 && model.comicReady &&
          std::abs(model.bookmark().anchor.fraction - fraction) < 0.04,
        "Narrow fallback must restore progress retained by the fully visible wide spread");
  scene.size = {80, 32};
  scene.settle();
  check(model.fixedSpreadActive && panRange() == 0 && model.comicReady,
        "Widening must finish readiness when the whole spread fits again");
  model.turnFixedPage(1);
  scene.settle();
  model.selectPageLayout(PageLayout::ONE_PAGE);
  scene.settle();
  check(model.comicPage == 2 && model.bookmark().anchor.fraction == 0 && model.comicView.offsetY == 0,
        "Changing the active spread must discard the previous page's deferred position");

  model.edge(false);
  scene.settle();
  model.move(std::max<std::int64_t>(1, panRange() / (2 * model.comicCell.height)));
  scene.settle();
  check(model.comicPage == 0 && model.bookmark().anchor.fraction > 0, "Home fixture must pan within the first page");
  model.selectPageLayout(PageLayout::TWO_PAGES);
  scene.settle();
  check(panRange() == 0 && model.bookmark().anchor.fraction > 0, "Home must be tested with a deferred anchor");
  model.edge(false);
  scene.settle();
  model.selectPageLayout(PageLayout::ONE_PAGE);
  scene.settle();
  check(model.comicPage == 0 && model.comicReady && model.bookmark().anchor.fraction == 0 &&
          model.comicView.offsetY == 0,
        "Explicit Home on the already active boundary page must replace its deferred anchor with the top");
}

struct TextPaint {
  CellPoint origin;
  CellRect clip;
  std::string bytes;
  CellStyle style;
  std::size_t first{}, count{};
  bool operator==(const TextPaint &) const = default;
};

class TextCapture final : public PaintContext {
public:
  std::vector<TextPaint> commands;

  bool contains(std::string_view needle) const {
    for (const auto &run : commands) {
      const auto text = ReadingModel::require(GraphemeText::from(run.bytes, {}), "Captured text graphemes");
      const auto graphemes = text.graphemes();
      const auto first = std::min(run.first, graphemes.size());
      const auto end = first + std::min(run.count, graphemes.size() - first);
      auto x = run.origin.x;
      std::string visible;

      for (auto index = first; index < end; ++index) {
        const auto &grapheme = graphemes[index];
        if (run.clip.contains(CellPoint{x, run.origin.y}) &&
            run.clip.contains(CellPoint{x + grapheme.cells - 1, run.origin.y})) {
          visible.append(run.bytes, grapheme.byte_begin, grapheme.byte_end - grapheme.byte_begin);
        }
        x += grapheme.cells;
      }

      if (visible.contains(needle)) {
        return true;
      }
    }

    return false;
  }

  std::expected<void, TreeError> submit(std::span<const RenderCommand> values) override {
    for (const auto &value : values) {
      if (const auto *text = std::get_if<TextCommand>(&value))
        commands.push_back({text->origin, text->clip, std::string(text->text.bytes()), text->style, text->firstGrapheme,
                            text->graphemeCount});
    }
    return {};
  }
};

auto acceptedPaint(SceneFixture &view) {
  TextCapture captured;
  ReadingModel::require(view.app->tree().frame([&] {
    ReadingModel::require(view.app->tree().paint(view.chrome->pane.text.node(), captured), "Reference text paint");
  }),
                        "Reference text frame");
  return captured.commands;
}

void sourceChooserOptions() {
  const auto options = bookFileDialogOptions({}, {});

  check(validFileDialogOptions(options) && options.suffixes.empty(),
        "Source chooser must show all files, including extensionless names");
}

void checkReadingDivider(SceneFixture &scene, bool visible);

void boundedTextNavigation() {
  StateDirectory fixture;
  const auto file = fixture.path / "huge.txt";
  constexpr std::size_t FILE_BYTES = 65 * 1024 * 1024;
  constexpr std::string_view START = "HUGE START\n";
  constexpr std::string_view END = "\nHUGE END\n";
  const std::string row = "HUGE PAYLOAD 0123456789\n";
  std::string chunk;

  while (chunk.size() < 64 * 1024) {
    chunk += row;
  }

  {
    std::ofstream output(file, std::ios::binary);

    output << START;

    auto remaining = FILE_BYTES - START.size() - END.size();

    while (remaining) {
      const auto count = std::min(remaining, chunk.size());

      output.write(chunk.data(), static_cast<std::streamsize>(count));
      remaining -= count;
    }

    output << END;
    check(static_cast<bool>(output), "Could not write real bounded UI fixture");
  }

  ModelFixture book(file, fixture.path / "positions", 40);

  check(book.model->textFile && book.model->document->format == BookFormat::TEXT &&
          book.model->document->blocks.empty() && !book.model->document->textDecoding,
        "Huge TXT must open as metadata plus a provisional bounded source");
  check(book.root->usage().bytes < 4 * 1024 * 1024, "Cold huge open must not admit a whole-file text copy");
  const auto originalAlignment = book.model->preference.alignment;

  book.model->cycleAlignment();
  check(book.model->preference.alignment == originalAlignment,
        "Bounded physical-line viewer must not offer an unsupported alignment mutation");
  book.model->selectPageLayout(PageLayout::TWO_PAGES);

  SceneFixture scene(book);

  scene.size = {144, 24};
  scene.settle();

  const auto status = [&] {
    return ReadingModel::require(documentViewStatus(scene.app->tree(), scene.chrome->pane.bounded.node()),
                                 "Bounded fixture status");
  };
  auto initial = status();

  check(!initial.error && !initial.preparing && initial.byteExtent == FILE_BYTES && initial.effectiveColumnCount == 2 &&
          initial.visibleRowCapacity == 2 * initial.rowsPerColumn,
        "Huge TXT must produce one accepted native two-column frame");
  checkReadingDivider(scene, true);
  check(boundedPage(*book.model, scene.chrome->pane.bounded, 1), "Bounded page was not admitted");
  scene.settle();

  auto advanced = status();

  check(advanced.byteOffset > initial.byteOffset && !advanced.error, "Native bounded paging did not advance");
  check(book.model->bookmark().sourceByteOffset == advanced.byteOffset && !book.model->bookmark().textByteOffset,
        "Bounded frame must synchronize only original-byte bookmarks");
  check(boundedSeek(*book.model, scene.chrome->pane.bounded, FILE_BYTES - 128), "Far source-byte seek was rejected");
  scene.settle();
  check(!status().error && status().byteOffset == FILE_BYTES - 128, "Far seek narrowed or changed original bytes");
  check(boundedEdge(*book.model, scene.chrome->pane.bounded, true), "Bounded End was rejected");
  scene.settle();

  const auto tail = status();
  const auto text =
    bounded_ui::statusText({BookFormat::TEXT, TextEncoding::AUTO, book.model->document->textLayout, 2, tail});

  check(!tail.error && tail.finalEnd && text.find("provisional") != std::string::npos &&
          text.find("validated") == std::string::npos,
        "Far End must remain provisional without a hidden complete validation claim");
  scene.size = {48, 24};
  scene.settle();
  const auto narrowStatus = status();

  if (narrowStatus.effectiveColumnCount != 1 || narrowStatus.byteOffset != tail.byteOffset) {
    std::cout << "Bounded narrow diagnostic: tail=" << tail.byteOffset << " narrow=" << narrowStatus.byteOffset
              << " visible=" << narrowStatus.visibleByteOffset
              << " columns=" << static_cast<unsigned>(narrowStatus.effectiveColumnCount)
              << " rows=" << narrowStatus.rowsPerColumn << " preparing=" << narrowStatus.preparing
              << " error=" << (narrowStatus.error ? static_cast<int>(narrowStatus.error->code) : -1) << '\n';
  }

  check(narrowStatus.effectiveColumnCount == 1 && narrowStatus.byteOffset == tail.byteOffset,
        "Narrow bounded fallback lost its requested original-byte anchor");
  checkReadingDivider(scene, false);
  scene.size = {144, 24};
  scene.settle();
  check(status().effectiveColumnCount == 2 && status().byteOffset == tail.byteOffset,
        "Widening must restore the requested bounded columns and anchor");
  checkReadingDivider(scene, true);
  check(boundedEdge(*book.model, scene.chrome->pane.bounded, false), "Bounded Home was rejected");
  scene.settle();
  check(status().byteOffset == 0, "Bounded Home did not supersede the tail intent");

  bool rejected = false;

  for (unsigned command = 0; command != 65; ++command) {
    // Adjacent equal native intents may coalesce. Alternating row/page intents
    // exercise actual mixed-order FIFO admission rather than a coalesced count.
    const bool accepted = command % 2 == 0 ? boundedPage(*book.model, scene.chrome->pane.bounded, 1)
                                           : boundedMove(*book.model, scene.chrome->pane.bounded, 1);

    if (!accepted) {
      rejected = true;
      break;
    }
  }

  check(rejected && book.model->notice == bounded_ui::BUSY_NOTICE,
        "Rejected native FIFO admission must report backpressure without throwing");
  check(boundedEdge(*book.model, scene.chrome->pane.bounded, false), "Home must supersede a full relative queue");
  scene.settle();
  check(status().byteOffset == 0, "A superseded page queue escaped after Home");

  // Search cancellation restores a mark, then a later command arrives before
  // the afterDispatch service turn. Newer absolute input must win this batch.
  check(boundedSeek(*book.model, scene.chrome->pane.bounded, 1024), "Search-origin seek was rejected");
  scene.settle();
  scene.boundedSearch->show();
  check(boundedSeek(*book.model, scene.chrome->pane.bounded, 4096), "Search-result seek was rejected");
  scene.settle();
  check(scene.boundedSearch->input(KeyEvent{.key = InputKey::ESCAPE}), "Bounded search Escape was ignored");
  check(book.model->pendingSourceSeek == 1024, "Search cancel must retain its deferred original-byte origin");
  check(boundedEdge(*book.model, scene.chrome->pane.bounded, false), "Home after search cancel was rejected");
  scene.settle();
  check(status().byteOffset == 0 && !book.model->pendingSourceSeek,
        "Older search restore superseded newer accepted Home");

  auto history = book.model->bookmark();

  history.sourceByteOffset = 1024;
  book.model->restoreBookmark(history);
  check(boundedPage(*book.model, scene.chrome->pane.bounded, 1), "Page after history restore was rejected");
  check(!book.model->pendingSourceSeek, "Relative input must first admit the older restore");
  scene.settle();
  check(status().byteOffset > 1024, "Older deferred restore cancelled a newer accepted page");

  const auto source = fixture.path / "huge.cpp";

  std::filesystem::copy_file(file, source);

  const auto sourceProfile = fixture.path / "positions" /
                             std::format("bounded-v1-{}-{}", static_cast<unsigned>(BookFormat::SOURCE),
                                         static_cast<unsigned>(TextEncoding::AUTO));
  PositionStore sourcePositions(sourceProfile);
  ReadingPosition savedSource;

  savedSource.sourceByteOffset = 2048;
  sourcePositions.save(source, savedSource);
  book.model->open(source);
  check(!boundedPage(*book.model, scene.chrome->pane.bounded, 1),
        "Input before source rebind must be rejected instead of targeting the previous book");
  {
    const auto usage = book.root->usage();
    const auto capacity = book.root->options().maxBytes;
    auto pressure = ReadingModel::require(book.root->reserve({capacity - usage.bytes}), "Bounded rebind pressure");

    scene.afterDispatch();
    check(book.model->notice == bounded_ui::BUSY_NOTICE &&
            book.model->boundedSourceGeneration != book.model->bookGeneration,
          "Source rebind backpressure must retain pending generation without throwing");
    book.model->save();
    check(sourcePositions.load(source)->sourceByteOffset == 2048 && book.model->unsaved,
          "Refused rebind/stop must preserve the previous nonzero persisted original-byte mark");
    scene.boundedSearch->show();
    check(!book.model->resumeBoundedSearch, "Search before rebind must not target the previous book's source");
  }
  scene.settle();
  check(book.model->boundedSourceGeneration == book.model->bookGeneration && status().byteOffset == 2048,
        "Releasing pressure did not admit the pending source and its saved nonzero original-byte mark");
  check(book.model->textFile && book.model->document->format == BookFormat::SOURCE &&
          book.model->document->blocks.empty() && status().language == DocumentLanguage::PLAIN,
        "Huge source must retain its classified format without eager syntax materialization");

  const auto eager = fixture.path / "small.txt";

  std::ofstream(eager) << "int main() { return 0; }\n";
  book.model->open(eager);
  {
    const auto usage = book.root->usage();
    const auto capacity = book.root->options().maxBytes;
    auto pressure = ReadingModel::require(book.root->reserve({capacity - usage.bytes}), "Bounded release pressure");

    scene.afterDispatch();
    check(book.model->notice == bounded_ui::BUSY_NOTICE,
          "Releasing bounded source under pressure must defer without throwing");
    bool busyStatus = false;
    ReadingModel::require(scene.app->tree().read(scene.chrome->pane.status.node(),
                                                 [&](const Label &label) {
                                                   busyStatus = label.text().bytes() == bounded_ui::BUSY_NOTICE;
                                                 }),
                          "Bounded busy status read");
    check(busyStatus, "Backpressure must update the status while source release is deferred");
  }
  scene.settle();
  check(book.model->notice != bounded_ui::BUSY_NOTICE, "Successful source release must clear stale busy status");
  check(!book.model->textFile && book.model->document->format == BookFormat::TEXT &&
          !book.model->document->blocks.empty() &&
          scene.chrome->pane.node() == Node<Widget>(scene.chrome->pane.text.node()),
        "Opening small TXT after huge source did not return to the ordinary viewport");
  const auto smallSource = fixture.path / "small.cpp";
  std::ofstream(smallSource) << "int main() { return 0; }\n";
  book.model->open(smallSource);
  scene.settle();
  check(book.model->textFile && book.model->document->format == BookFormat::SOURCE &&
          book.model->document->blocks.empty() && !book.model->boundedCodeProfile &&
          scene.chrome->pane.node() == Node<Widget>(scene.chrome->pane.bounded.node()),
        "Small SOURCE did not reuse the cold viewer while preserving explicit OFF");
}

void checkReadingDivider(SceneFixture &scene, bool visible) {
  CellPoint leftTextPoint, rightTextPoint;

  ReadingModel::require(scene.app->tree().frame([&] {
    const auto snapshot = ReadingModel::require(
      LayoutSnapshot::capture(scene.app->tree(), scene.app->root(), LayoutSnapshotProfile::GEOMETRY),
      "Reading divider snapshot");
    const auto decoration =
      ReadingModel::require(snapshot.geometry(scene.chrome->pane.divider.node()), "Reading divider geometry");

    check(decoration.visible == visible, "Divider visibility disagrees with the accepted page layout");

    if (!visible)
      return;

    check(decoration.geometry.surface.size().width == 1, "A page divider must not cover an entire input viewport");
    TextCapture paint;

    ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.divider.node(), paint), "Reading divider paint");
    check(paint.commands.size() == static_cast<std::size_t>(decoration.geometry.surface.size().height),
          "Divider must span exactly the reading body");

    for (const auto &command : paint.commands)
      check(command.bytes == "│" && command.origin.x == 0, "Divider emitted content outside its single gutter cell");

    const auto text = ReadingModel::require(snapshot.geometry(scene.chrome->pane.node()), "Reading pointer geometry");
    auto viewport = text.geometry.surface;
    const bool bounded = scene.chrome->pane.node() == Node<Widget>(scene.chrome->pane.bounded.node());

    if (bounded) {
      check(text.scrollArea.has_value(), "Bounded divider requires the actual inner viewport snapshot");
      const auto &placement = text.scrollArea->placement;
      const auto origin = viewport.origin();

      viewport = ReadingModel::require(
        CellRect::from({origin.x + placement.viewportOrigin.x, origin.y + placement.viewportOrigin.y},
                       placement.viewport),
        "Bounded divider inner rectangle");
    }

    const auto origin = viewport.origin();
    const auto focus = bounded ? 0 : DOCUMENT_FOCUS_GUTTER;
    const auto columnWidth = (viewport.size().width - focus - READING_VIEW.columnGapCells) / 2;
    const auto gapStart = origin.x + focus + columnWidth;
    const auto gapEnd = gapStart + READING_VIEW.columnGapCells;
    const auto line = decoration.geometry.surface;

    check(line.origin().x >= gapStart && line.origin().x < gapEnd,
          "Divider must lie in the actual native inter-column gutter, not over page text");
    check(line.origin().y == origin.y && line.size().height == viewport.size().height,
          "Divider must match the inner reading body and leave native frames/bars untouched");

    leftTextPoint = {gapStart - 1, origin.y + 2};
    rightTextPoint = {gapEnd, origin.y + 2};
  }),
                        "Reading divider frame");

  if (visible) {
    for (const auto point : {leftTextPoint, rightTextPoint}) {
      const auto target = ReadingModel::require(scene.app->router().hitTest(point), "Reading text hit test");

      check(target == scene.chrome->pane.node(), "Divider intercepted text immediately adjacent to the native gutter");
    }
  }
}

void boundedSqlSyntax() {
  StateDirectory fixture;
  const auto file = fixture.path / "huge.sql";
  constexpr std::size_t FILE_BYTES = 65 * 1024 * 1024;
  constexpr std::string_view START =
    "/*!40000 ALTER TABLE `demo` DISABLE KEYS */;\r\n\r\nSELECT 7, 'hello'; -- comment\n";
  constexpr std::string_view END = "\nSELECT 19, 'tail';\n";
  const std::string row = "INSERT INTO `demo` VALUES (1, 'data');\n";
  std::string chunk;

  while (chunk.size() < 64 * 1024) {
    chunk += row;
  }

  {
    std::ofstream output(file, std::ios::binary);

    output << START;

    auto remaining = FILE_BYTES - START.size() - END.size();

    while (remaining) {
      const auto count = std::min(remaining, chunk.size());

      output.write(chunk.data(), static_cast<std::streamsize>(count));
      remaining -= count;
    }

    output << END;
    check(static_cast<bool>(output), "Could not write real SQL syntax fixture");
  }

  check(bounded_ui::sourceLanguage(file, BookFormat::SOURCE, {}) == DocumentLanguage::MYSQL_LEXICAL,
        "MySQL executable-comment header must select its native profile");
  check(bounded_ui::sourceLanguage(file, BookFormat::TEXT, {}) == DocumentLanguage::PLAIN,
        "Text must not gain SQL syntax from a source-looking filename");
  check(bounded_ui::sourceLanguage(file, BookFormat::SOURCE, {.mode = SyntaxMode::OFF}) == DocumentLanguage::PLAIN &&
          bounded_ui::sourceLanguage(file, BookFormat::SOURCE, {.mode = SyntaxMode::AUTHOR}) == DocumentLanguage::PLAIN,
        "OFF and AUTHOR must not request lexical inference");
  check(bounded_ui::sourceLanguage(file, BookFormat::SOURCE, {.language = "plain"}) == DocumentLanguage::PLAIN &&
          bounded_ui::sourceLanguage(file, BookFormat::SOURCE, {.language = "sql"}) ==
            DocumentLanguage::POSTGRESQL_LEXICAL,
        "An explicit source language must take precedence over dialect evidence");
  check(bounded_ui::sourceLanguage("unknown.cpp", BookFormat::SOURCE, {}) == DocumentLanguage::PLAIN,
        "An unsupported native language must keep the bounded plain fallback");

  check(bounded_ui::sourceCodeProfile("example.d", BookFormat::SOURCE, {}) == findCodeLanguage("d") &&
          bounded_ui::sourceCodeProfile("example.fs", BookFormat::SOURCE, {}) == findCodeLanguage("fsharp"),
        "D and FSharp standalone sources must use shared profiles");
  check(bounded_ui::sourceCodeProfile("example.d", BookFormat::TEXT, {}) == nullptr &&
          bounded_ui::sourceCodeProfile("example.d", BookFormat::SOURCE, {.mode = SyntaxMode::OFF}) == nullptr &&
          bounded_ui::sourceCodeProfile("example.d", BookFormat::SOURCE, {.mode = SyntaxMode::AUTHOR}) == nullptr &&
          bounded_ui::sourceCodeProfile("example.d", BookFormat::SOURCE, {.language = "plain"}) == nullptr,
        "Plain formats and explicit syntax policies must not start a shared source job");
  check(bounded_ui::sourceCodeProfile("example.d", BookFormat::SOURCE, {.language = "F#"}) ==
          findCodeLanguage("fsharp"),
        "An explicit shared source profile must precede the filename hint");
  check(bounded_ui::sourceCodeProfile("dump.sql", BookFormat::SOURCE, {}, DocumentLanguage::MYSQL_LEXICAL) ==
            findCodeLanguage("mysql") &&
          bounded_ui::sourceCodeProfile("dump.sql", BookFormat::SOURCE, {.language = "sql"},
                                        DocumentLanguage::MYSQL_LEXICAL) == findCodeLanguage("sql"),
        "Bounded dialect evidence must select MySQL without overriding an explicit SQL choice");
  const auto sharedConfig = bounded_ui::viewConfig(PageLayout::TWO_PAGES, TextEncoding::UTF16_LE,
                                                   DocumentLanguage::PLAIN, true, findCodeLanguage("d"));
  check(sharedConfig.language == DocumentLanguage::PLAIN && sharedConfig.codeSyntax &&
          sharedConfig.codeSyntax->language == findCodeLanguage("d") &&
          sharedConfig.syntax == DocumentSyntaxPolicy::AUTO && sharedConfig.columnCount == 2 &&
          sharedConfig.decoder.explicitEncoding == DocumentEncoding::UTF16LE && sharedConfig.decoder.rejectNul,
        "Shared code must retain two pages, codec and NUL policy with automatic source refinement");

  DocumentViewStatus limited;

  limited.language = DocumentLanguage::MYSQL_LEXICAL;
  limited.preparing = false;
  limited.highlighting = DocumentSyntaxState::RESOURCE_LIMIT;
  check(bounded_ui::syntaxText(limited) == "plain (resource limit)",
        "A stopped syntax job with no roles must not claim pending work");
  limited.highlighting = DocumentSyntaxState::UNAVAILABLE;
  check(bounded_ui::syntaxText(limited) == "plain (unavailable)",
        "A failed optional job must report its plain fallback");
  limited.syntaxAccuracy = DocumentSyntaxAccuracy::PREVIEW;
  limited.highlighting = DocumentSyntaxState::REPLAY_UNAVAILABLE;
  check(bounded_ui::syntaxText(limited) == "preview (context unavailable)",
        "Retained preview roles must preserve their accuracy independently of the recovery failure");

  DocumentViewStatus sharedStatus;
  sharedStatus.codeLanguage = "d";
  sharedStatus.highlighting = DocumentSyntaxState::PREVIEW;
  sharedStatus.syntaxAccuracy = DocumentSyntaxAccuracy::PREVIEW;
  sharedStatus.sourceHighlighting = true;
  check(bounded_ui::syntaxText(sharedStatus) == "preview (refining)",
        "Generic source progress must not be mislabeled plain by the legacy native enum");

  constexpr std::size_t SYNTAX_WINDOW_BYTES = 8 * 1024 * 1024;
  ModelFixture book(file, {}, 72, {}, false, SyntaxMode::AUTO);
  book.model->viewOptions.sourceLineNumbers = true;

  check(book.root->usage().bytes < SYNTAX_WINDOW_BYTES, "Cold SQL opening must not retain a whole-source copy");
  check(book.model->textFile && book.model->document->blocks.empty() &&
          book.model->boundedLanguage == DocumentLanguage::MYSQL_LEXICAL,
        "Large SQL must retain metadata only and its selected native profile");

  SceneFixture scene(book);
  // The scene also owns a fixed CSV presentation reservation unrelated to SQL.
  // Measure syntax preparation against this cold infrastructure baseline.
  check(scene.executor.submissions == 0 && !scene.executor.job,
        "Cold scene baseline must precede all SQL worker preparation");
  const auto coldSceneBytes = book.root->usage().bytes;

  scene.size = {120, 28};
  scene.settle();

  const auto status = [&] {
    return ReadingModel::require(documentViewStatus(scene.app->tree(), scene.chrome->pane.bounded.node()),
                                 "SQL syntax status");
  };
  const auto initial = status();

  const bool qualifiedInitial =
    (initial.syntaxAccuracy == DocumentSyntaxAccuracy::PREVIEW &&
     initial.highlighting == DocumentSyntaxState::PREVIEW) ||
    (initial.syntaxAccuracy == DocumentSyntaxAccuracy::EXACT && initial.highlighting == DocumentSyntaxState::READY);
  check(!initial.error && !initial.preparing && initial.language == DocumentLanguage::PLAIN &&
          initial.codeLanguage == "mysql" && initial.syntax == DocumentSyntaxPolicy::AUTO &&
          !initial.codeLanguage.empty() && qualifiedInitial,
        "Cold SQL AUTO must preserve a qualified native EXACT frame or completed local PREVIEW");
  const auto paint = [&] {
    TextCapture captured;

    ReadingModel::require(scene.app->tree().frame([&] {
      ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.bounded.node(), captured), "SQL source paint");
    }),
                          "SQL source paint frame");

    return captured.commands;
  };
  const auto painted = paint();
  const auto header = std::ranges::find_if(painted, [](const auto &run) {
    return run.bytes.starts_with("/*!40000");
  });
  const auto select = std::ranges::find_if(painted, [](const auto &run) {
    return run.bytes.starts_with("SELECT 7,");
  });

  check(header != painted.end() && select != painted.end() && select->origin.y == header->origin.y + 2,
        "The literal SQL projection must preserve CRLF and its intervening blank physical line");
  check(std::ranges::any_of(painted,
                            [&](const auto &run) {
                              return run.bytes == "      2  " && run.origin.y == header->origin.y + 1;
                            }),
        "The preserved blank source line must retain its proven physical line number");
  check(std::ranges::any_of(painted,
                            [&](const auto &run) {
                              return run.bytes.starts_with("INSERT INTO") && run.origin.y == select->origin.y + 1;
                            }),
        "A source LF must start the following SQL statement on its own physical row");

  check(boundedSeek(*book.model, scene.chrome->pane.bounded, FILE_BYTES - 96), "SQL far seek was rejected");
  scene.settle();

  const auto far = status();

  check(!far.error && !far.preparing && far.byteOffset == FILE_BYTES - 96 &&
          far.syntaxAccuracy == DocumentSyntaxAccuracy::PREVIEW && far.highlighting == DocumentSyntaxState::PREVIEW &&
          far.syntax == DocumentSyntaxPolicy::AUTO,
        "A cold distant SQL seek must remain a bounded, honestly marked preview");
  const auto farBytes = book.root->usage().bytes;
  const auto preparedBytes = farBytes > coldSceneBytes ? farBytes - coldSceneBytes : 0;
  std::cout << "SQL retained reservations: cold-scene=" << coldSceneBytes << ", far=" << farBytes
            << ", incremental=" << preparedBytes << ", limit=" << SYNTAX_WINDOW_BYTES << '\n';
  check(preparedBytes < SYNTAX_WINDOW_BYTES,
        "SQL syntax preparation must not materialize the whole source under the shared budget");
  check(bounded_ui::statusText({BookFormat::SOURCE, TextEncoding::AUTO, {}, 1, far}).find("syntax preview") !=
          std::string::npos,
        "The visible SQL status must distinguish provisional lexical context");
  check(boundedEdge(*book.model, scene.chrome->pane.bounded, false), "SQL Home was rejected");
  scene.settle();
  check(status().syntaxAccuracy != DocumentSyntaxAccuracy::NONE && status().byteOffset == 0 && !status().error,
        "SQL Home must retain qualified colors at the original-byte origin");

  const auto text = fixture.path / "same-content.txt";

  std::filesystem::copy_file(file, text);
  book.model->open(text);
  scene.settle();
  check(status().language == DocumentLanguage::PLAIN && status().highlighting == DocumentSyntaxState::DISABLED,
        "Rebinding from source to TXT must clear the previous native SQL profile");
  check(!std::ranges::any_of(paint(),
                             [](const auto &run) {
                               return run.bytes == "      1  ";
                             }),
        "Rebinding to ordinary text must remove the source line gutter");
  book.model->open(file);
  scene.settle();
  check(status().language == DocumentLanguage::PLAIN && status().codeLanguage == "mysql" &&
          status().syntaxAccuracy != DocumentSyntaxAccuracy::NONE && !status().codeLanguage.empty(),
        "Rebinding from TXT to source must restore its native dialect and shared lexical profile");
}

void twoColumnTextNavigation() {
  StateDirectory state;
  const auto file = state.path / "two-column.txt";
  {
    std::ofstream output(file);
    for (unsigned row = 0; row != 160; ++row)
      output << "Unique row " << row << ": " << std::string(80, 'x') << "\n\n";
  }
  ModelFixture book(file, {}, 40);
  book.model->selectPageLayout(PageLayout::TWO_PAGES);
  // Start both independently prepared scenes at the same natural source origin.
  book.model->pendingReveal.reset();
  SceneFixture scene(book);
  scene.size = {110, 24};
  scene.settle();
  auto status = ReadingModel::require(mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()),
                                      "Read initial two-column frame");
  check(status.anchor && !status.preparing && !status.error && status.effectiveColumnCount == 2 &&
          status.visibleRowCapacity == status.rowsPerColumn * 2,
        "Two-page text must be one committed native frame containing two complete columns");
  check(book.model->pageStepRows() == status.visibleRowCapacity,
        "Reader page commands must advance exactly one full native spread");
  checkReadingDivider(scene, true);
  const auto fullSpreadRows = status.visibleRowCapacity;
  book.model->pageBy(1);
  scene.pump();
  checkReadingDivider(scene, true);
  scene.settle();
  status = ReadingModel::require(mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()),
                                 "Read next two-column frame");
  {
    ModelFixture reference(file, {}, 40);
    reference.model->selectPageLayout(PageLayout::TWO_PAGES);
    reference.model->pendingReveal.reset();
    SceneFixture referenceScene(reference);
    referenceScene.size = scene.size;
    referenceScene.settle();
    reference.model->move(fullSpreadRows);
    referenceScene.settle();
    const auto explicitFrame = ReadingModel::require(
      mixedDocumentViewStatus(referenceScene.app->tree(), referenceScene.chrome->pane.text.node()),
      "Read explicit full-spread reference");
    check(status.anchor && explicitFrame.anchor && !status.preparing && !status.error && !explicitFrame.preparing &&
            !explicitFrame.error && status.anchor->position == explicitFrame.anchor->position &&
            acceptedPaint(scene) == acceptedPaint(referenceScene),
          "PageDown must exactly match explicit 2H movement, anchor and positioned paint without overlap or gaps");
  }
  checkReadingDivider(scene, true);
  const auto anchor = status.anchor;
  book.model->selectPageLayout(PageLayout::ONE_PAGE);
  scene.settle();
  status = ReadingModel::require(mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()),
                                 "Read one-column replacement");
  check(status.anchor == anchor && status.effectiveColumnCount == 1,
        "Switching text layout must retain its first logical reading anchor");
  checkReadingDivider(scene, false);
  book.model->selectPageLayout(PageLayout::TWO_PAGES);
  scene.size = {48, 24};
  scene.settle();
  status = ReadingModel::require(mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()),
                                 "Read narrow native fallback");
  check(status.effectiveColumnCount == 1 && book.model->pageLayout == PageLayout::TWO_PAGES,
        "Narrow text must use native single-column fallback while retaining the requested layout");
  checkReadingDivider(scene, false);
  scene.size = {110, 24};
  scene.settle();
  status = ReadingModel::require(mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()),
                                 "Read widened native columns");
  check(status.effectiveColumnCount == 2, "Widening text must restore two columns automatically");
  checkReadingDivider(scene, true);

  scene.size = {240, 24};
  scene.settle();
  checkReadingDivider(scene, true);

  const auto table = state.path / "divider-switch.csv";
  {
    std::ofstream output(table);

    output << "name,value\nalpha,1\nbeta,2\n";
  }
  book.model->open(table);
  scene.settle();
  checkReadingDivider(scene, false);
  book.model->open(file);
  book.model->pendingReveal.reset();
  scene.settle();
  checkReadingDivider(scene, true);
}

void markdownScrollProgress(const std::filesystem::path &file) {
  constexpr unsigned MAX_PREPARATION_TURNS = 512;
  constexpr unsigned MAX_DOCUMENT_PAGES = 256;
  constexpr std::size_t TAIL_PROBE_BYTES = 128;
  ModelFixture book(file, {}, {}, ThemeMode::DARK, false, SyntaxMode::AUTO);
  SceneFixture scene(book);

  scene.size = {112, 34};

  const auto settled = [&] {
    unsigned idleTurns{};

    for (unsigned turn = 0; turn != MAX_PREPARATION_TURNS; ++turn) {
      scene.pump();
      scene.executor.runOne();
      scene.pump();
      const auto frame = ReadingModel::require(
        mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()), "Markdown progress status");

      check(!frame.error, "Markdown page preparation failed");

      if (frame.anchor && !frame.preparing && !book.model->pendingTextPages) {
        // A consumed page intent queues navigation after preparation. Observe a
        // subsequent preparation turn before accepting this frame as settled.
        if (++idleTurns == 2)
          return frame;
      } else {
        idleTurns = 0;
      }
    }
    throw std::runtime_error("Markdown page did not complete within the bounded worker turns");
  };

  const auto normalize = [](std::string_view text) {
    std::string result;

    for (const auto value : text)
      if (value != ' ' && value != '\n' && value != '\r' && value != '\t')
        result.push_back(value);

    return result;
  };
  const auto *last = std::get_if<Paragraph>(&book.model->document->blocks.back());

  check(last, "The Markdown progress fixture must end with a text paragraph");
  std::string ending;

  for (const auto &span : last->spans)
    ending += span.text;

  auto suffix = ending.size() > TAIL_PROBE_BYTES ? ending.size() - TAIL_PROBE_BYTES : 0;

  while (suffix < ending.size() && (static_cast<unsigned char>(ending[suffix]) & 0xc0) == 0x80)
    ++suffix;

  const auto wanted = normalize(std::string_view(ending).substr(suffix));

  check(!wanted.empty(), "The Markdown progress fixture needs nonempty final text");
  std::string original;

  for (const auto &block : book.model->document->blocks)
    if (const auto *paragraph = std::get_if<Paragraph>(&block))
      for (const auto &span : paragraph->spans)
        original += span.text;

  original = normalize(original);
  const auto occurrence = original.find(wanted);

  check(occurrence != std::string::npos && original.find(wanted, occurrence + 1) == std::string::npos,
        "The Markdown progress fixture needs a unique final text suffix");

  class ProgressCapture final : public PaintContext, public RasterPaintContext {
  public:
    TextCapture text;
    RasterPaintGeometry pixels;

    std::expected<void, TreeError> submit(std::span<const RenderCommand> values) override {
      return text.submit(values);
    }

    RasterPaintContext *rasterPaint() noexcept override {
      return this;
    }

    RasterPaintGeometry geometry() const noexcept override {
      return pixels;
    }

    std::expected<void, RasterError> submit(RasterCommand) override {
      return {};
    }
  };

  const auto tailVisible = [&] {
    ProgressCapture capture;

    capture.pixels = {{1, 2}, 1, RasterGeometryProvenance::EXPLICIT_OVERRIDE, book.raster->domainId()};
    ReadingModel::require(scene.app->tree().frame([&] {
      ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.text.node(), capture), "Progress mixed paint");
    }),
                          "Progress mixed frame");
    std::string visible;

    for (const auto &run : capture.text.commands) {
      const auto text = ReadingModel::require(GraphemeText::from(run.bytes, {}), "Progress paint graphemes");
      const auto graphemes = text.graphemes();
      const auto first = std::min(run.first, graphemes.size());
      const auto end = first + std::min(run.count, graphemes.size() - first);
      auto x = run.origin.x;

      for (auto index = first; index != end; ++index) {
        const auto &grapheme = graphemes[index];

        if (run.clip.contains(CellPoint{x, run.origin.y}) &&
            run.clip.contains(CellPoint{x + grapheme.cells - 1, run.origin.y}))
          visible.append(run.bytes, grapheme.byte_begin, grapheme.byte_end - grapheme.byte_begin);

        x += grapheme.cells;
      }
    }

    return normalize(visible).contains(wanted);
  };

  auto frame = settled();
  bool reachedEnd{};

  for (unsigned page = 0; page != MAX_DOCUMENT_PAGES; ++page) {
    if (tailVisible()) {
      reachedEnd = true;
      break;
    }

    book.model->pageBy(1);
    frame = settled();
  }

  check(reachedEnd, "Markdown pages failed to reach the document tail");
  book.model->edge(false);
  frame = settled();
  const auto *position = frame.anchor ? std::get_if<MixedTextPosition>(&frame.anchor->position) : nullptr;

  check(position && position->block.value == 1 && position->byteOffset == 0,
        "Markdown Home failed to restore the document origin");
  book.model->edge(true);
  frame = settled();

  check(tailVisible(), "Markdown End failed to show the final paragraph");
  std::cout << "Markdown page progress, Home and End checks passed.\n";
}

void hiddenContentsNavigation() {
  StateDirectory files;
  const auto file = files.path / "hidden-contents.fb2";
  {
    std::ofstream output(file);
    output << "<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\"><body>";
    for (unsigned chapter = 0; chapter != 2; ++chapter) {
      output << "<section id=\"chapter" << chapter << "\"><title><p>CHAPTER " << chapter << "</p></title>";
      for (unsigned paragraph = 0; paragraph != 15; ++paragraph)
        output << "<p>Chapter " << chapter << " paragraph " << paragraph << ": " << std::string(80, 'x') << "</p>";
      output << "</section>";
    }
    output << "</body></FictionBook>";
  }

  for (const auto theme : {ThemeMode::DARK, ThemeMode::LIGHT}) {
    for (const bool resize : {false, true}) {
      ModelFixture book(file, {}, {}, theme);
      SceneFixture scene(book);
      scene.size = {48, 20};
      scene.settle();
      const auto visibleColumns = book.model->sdk->presentation().tableViewportColumns;
      scene.chrome->showContents(*scene.app);
      scene.settle();
      check(book.model->fullPageContents(), "Narrow contents must hide the reading viewport");
      const auto hiddenColumns = book.model->sdk->presentation().tableViewportColumns;
      check(ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::DOWN}),
                                  "Select the second chapter"),
            "Contents must consume Down");
      scene.settle();
      check(book.model->tocIndex == 1, "Contents Down must select the second canonical target");
      const auto target = ReadingModel::require(book.model->sdk->target(book.model->document->contents[1].target),
                                                "Resolve the second chapter");

      if (resize)
        scene.size = {64, 24};
      check(ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::ENTER}),
                                  "Activate the second chapter"),
            "Contents must consume Enter");
      scene.settle();
      const auto frame = ReadingModel::require(
        mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()), "Read the selected chapter");
      check(!book.model->contents && frame.anchor && !frame.preparing && !frame.error &&
              frame.anchor->resource == book.model->sdk->source()->resource() &&
              frame.anchor->revision == book.model->sdk->revision() && frame.anchor->position == target.position,
            resize ? "Contents activation must retain the selected canonical chapter across a real resize"
                   : "Contents activation must retain the selected canonical chapter after hidden reading");
      check(hiddenColumns == visibleColumns, "Hidden reading must retain its last real presentation width");
      if (resize)
        check(book.model->sdk->presentation().tableViewportColumns != visibleColumns,
              "A visible resize must still apply its new width-qualified presentation");
    }
  }
}

void pendingTextPageGeometry() {
  StateDirectory state;
  const auto file = state.path / "pending-page-geometry.txt";
  {
    std::ofstream output(file);
    for (unsigned row = 0; row != 160; ++row)
      output << "Unique row " << row << ": " << std::string(80, 'x') << "\n\n";
  }
  ModelFixture book(file, {}, 40);
  book.model->selectPageLayout(PageLayout::TWO_PAGES);
  // Natural-origin assertions must clear both reveal and its retained logical
  // anchor: width-qualified book presentation otherwise restores that anchor
  // through an explicit reveal, whose global visual row is unproven.
  book.model->currentText.reset();
  book.model->pendingReveal.reset();
  SceneFixture scene(book);
  scene.size = {110, 24};
  scene.settle();
  const auto status = [&] {
    return ReadingModel::require(mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()),
                                 "Read pending page geometry");
  };
  const auto referenceFrame = [&](CellSize geometry, bool precedingRow = false) {
    ModelFixture reference(file, {}, 40);
    reference.model->selectPageLayout(PageLayout::TWO_PAGES);
    reference.model->currentText.reset();
    reference.model->pendingReveal.reset();
    SceneFixture referenceScene(reference);
    referenceScene.size = geometry;
    referenceScene.settle();
    auto frame = ReadingModel::require(
      mixedDocumentViewStatus(referenceScene.app->tree(), referenceScene.chrome->pane.text.node()), "Reference status");
    check(frame.anchor && !frame.preparing && !frame.error, "Reference geometry must commit before explicit movement");
    if (precedingRow) {
      reference.model->move(1);
      referenceScene.settle();
    }
    const auto step =
      frame.effectiveColumnCount == 2 ? frame.visibleRowCapacity : std::max(1, frame.rowsPerColumn - PAGE_OVERLAP);
    reference.model->move(step);
    referenceScene.settle();
    frame = ReadingModel::require(
      mixedDocumentViewStatus(referenceScene.app->tree(), referenceScene.chrome->pane.text.node()),
      "Reference moved status");
    check(frame.anchor && !frame.preparing && !frame.error, "Reference explicit page rows must commit");
    return std::pair{*frame.anchor, acceptedPaint(referenceScene)};
  };
  const auto atDocumentOrigin = [](const auto &frame) {
    const auto *position = frame.anchor ? std::get_if<MixedTextPosition>(&frame.anchor->position) : nullptr;

    return position && position->block.value == 1 && position->byteOffset == 0;
  };
  const auto initialStatus = status();

  const auto initialMessage =
    std::format("Pending page fixture must start in two columns: columns={}, firstRow={}, preparing={}, error={}",
                static_cast<unsigned>(initialStatus.effectiveColumnCount),
                initialStatus.firstRow ? std::to_string(*initialStatus.firstRow) : "unknown", initialStatus.preparing,
                initialStatus.error ? std::to_string(static_cast<int>(*initialStatus.error)) : "none");

  check(initialStatus.effectiveColumnCount == 2 && initialStatus.firstRow == 0 && atDocumentOrigin(initialStatus) &&
          !initialStatus.preparing && !initialStatus.error,
        initialMessage.c_str());
  scene.size = {48, 24};
  scene.pump();
  check(status().preparing && status().effectiveColumnCount == 2,
        "The narrow reflow must still retain its earlier two-column frame before worker completion");
  checkReadingDivider(scene, false);
  book.model->pageBy(1);
  check(book.model->textPageIntentChanged,
        "New semantic page input must request a wakeup independently of menu refresh");
  scene.pump();
  check(!book.model->textPageIntentChanged && book.model->pendingTextPages == 1 && book.model->pendingRows == 0,
        "PageDown during reflow must retain page intent without converting stale capacity into rows");
  scene.settle();
  auto committed = status();
  const auto narrowReference = referenceFrame(scene.size);
  check(!committed.preparing && committed.effectiveColumnCount == 1 && committed.anchor &&
          committed.anchor->position == narrowReference.first.position &&
          acceptedPaint(scene) == narrowReference.second && book.model->pendingTextPages == 0,
        "Deferred PageDown must exactly match fresh single-column explicit page rows, anchor and accepted paint");

  book.model->open(file);
  book.model->currentText.reset();
  book.model->pendingReveal.reset();
  scene.settle();
  const auto reopenedStatus = status();

  check(reopenedStatus.firstRow == 0 && atDocumentOrigin(reopenedStatus),
        "A fresh natural origin must reset the second reflow scenario");
  scene.size = {110, 32};
  scene.pump();
  check(status().preparing, "Height-changing reflow must be pending before worker completion");
  checkReadingDivider(scene, false);
  book.model->pageBy(1);
  scene.pump();
  check(book.model->pendingTextPages == 1, "A height-changing reflow must retain semantic page intent");
  scene.settle();
  committed = status();
  const auto heightReference = referenceFrame(scene.size);
  check(!committed.preparing && committed.effectiveColumnCount == 2 && committed.anchor &&
          committed.anchor->position == heightReference.first.position &&
          acceptedPaint(scene) == heightReference.second && book.model->pendingTextPages == 0,
        "Deferred PageDown must exactly match the new two-column explicit page rows, anchor and accepted paint");

  for (const bool geometryFailure : {false, true}) {
    book.model->open(file);
    book.model->currentText.reset();
    book.model->pendingReveal.reset();
    scene.settle();
    scene.executor.reject = true;
    if (geometryFailure)
      scene.size = {48, 24};
    else
      book.model->move(1);
    scene.pump();
    check(status().error == SourceError::NO_MEMORY, "Controlled native preparation must fail visibly");
    checkReadingDivider(scene, false);
    const auto submissions = scene.executor.submissions;
    scene.pump();
    scene.pump();
    check(scene.executor.submissions == submissions, "A failed page layout must not retry automatically every frame");
    scene.executor.reject = false;
    scene.pump();
    check(status().error && scene.executor.submissions == submissions,
          "Recovering capacity alone must leave the failed layout waiting for explicit input");
    book.model->pageBy(1);
    scene.pump();
    check(scene.executor.submissions > submissions,
          "Fresh semantic page input must explicitly retry a failed native preparation");
    scene.settle();
    committed = status();
    const auto recoveredReference = referenceFrame(scene.size, !geometryFailure);
    check(!committed.preparing && !committed.error && committed.anchor &&
            committed.anchor->position == recoveredReference.first.position &&
            acceptedPaint(scene) == recoveredReference.second && book.model->pendingTextPages == 0,
          "Recovered semantic page input must exactly match the reference anchor and accepted paint");
  }
}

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
  check(model.comicReady && model.comicPlacement && model.comicPage == 1 && model.comicPlacement->atTop &&
          model.comicPlacement->pan.y == 0,
        "Opposite input must be retained through preparation without skipping a page");
  model.move(1);
  scene.settle();
  check(model.comicReady && model.comicPage == 1 && !model.comicPlacement->atTop &&
          model.comicPlacement->pan.y == model.comicCell.height,
        "A separate accepted input must pan exactly one terminal row");
  model.move(-1);
  scene.settle();
  check(model.comicReady && model.comicPage == 1 && model.comicPlacement->atTop && model.comicPlacement->pan.y == 0,
        "Fixture did not return to top after the accepted reverse pan");
  model.zoomComic(1);
  scene.afterDispatch();
  model.move(-1);
  scene.afterDispatch();
  check(model.comicPage == 1 && !model.comicReady, "Zoom left stale top-edge navigation eligible");
}

class PagePaintCapture final : public PaintContext, public RasterPaintContext {
public:
  explicit PagePaintCapture(RasterPaintGeometry geometry) : geometry_(geometry) {
  }

  std::vector<RasterResourceId> images;

  std::expected<void, TreeError> submit(std::span<const RenderCommand>) override {
    return {};
  }

  RasterPaintContext *rasterPaint() noexcept override {
    return this;
  }

  RasterPaintGeometry geometry() const noexcept override {
    return geometry_;
  }

  std::expected<void, RasterError> submit(RasterCommand command) override {
    images.push_back(command.image.id());
    return {};
  }

private:
  RasterPaintGeometry geometry_;
};

PagePaintCapture paintPage(SceneFixture &scene) {
  PagePaintCapture capture(*scene.app->rasterGeometry());
  ReadingModel::require(scene.app->tree().frame([&] {
    ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.image.node(), capture), "fixture page paint");
  }),
                        "fixture page frame");
  return capture;
}

void pendingPdfPage(const std::filesystem::path &fixture) {
  for (const bool clearNotice : {false, true}) {
    ModelFixture book(fixture);
    book.paged(BookFormat::PDF);
    SceneFixture scene(book);
    scene.settle();
    auto &model = *book.model;
    model.move(10);
    scene.settle();
    check(model.bookmark().anchor.fraction > 0, "PDF old page must have a nonzero saved pan");
    const auto old = paintPage(scene);
    check(old.images.size() == 1, "PDF baseline page did not paint");
    const auto previous = ReadingModel::require(imageViewportStatus(scene.app->tree(), scene.chrome->pane.image.node()),
                                                "PDF baseline status")
                            .committedResource;
    auto pages = std::dynamic_pointer_cast<const SolidPages>(model.comic);
    check(static_cast<bool>(pages), "PDF fixture provider is not controllable");
    pages->fail = true;
    model.comicPageBy(1);
    scene.pump();
    auto state = ReadingModel::require(imageViewportStatus(scene.app->tree(), scene.chrome->pane.image.node()),
                                       "PDF pending status");
    check(state.requestedResource == model.pageSource->resource() && state.committedResource == previous &&
            state.preparing,
          "PDF pending request must retain distinct committed page identity");
    check(paintPage(scene).images == old.images, "PDF old pixels must remain visible while replacement prepares");
    ThemePaintCapture status;
    ReadingModel::require(scene.app->tree().frame([&] {
      ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.status.node(), status),
                            "PDF loading status paint");
    }),
                          "PDF loading status frame");
    check(status.contains("Loading page 3/3"), "PDF pending pixels must carry an explicit target loading status");
    check(!model.comicReady && model.bookmark().anchor.block == 2 && model.bookmark().anchor.fraction == 0,
          "PDF old placement must not overwrite the new page's intended bookmark");
    scene.settle();
    check(!model.comicReady, "PDF replacement failure must not grant target readiness");
    ThemePaintCapture errorStatus;
    ReadingModel::require(scene.app->tree().frame([&] {
      ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.status.node(), errorStatus),
                            "PDF initial failure status paint");
    }),
                          "PDF initial failure status frame");
    check(errorStatus.contains("Page preparation failed"), "PDF replacement failure must remain observable");
    check(paintPage(scene).images == old.images, "PDF replacement failure must preserve permitted last-good pixels");
    check(model.bookmark().anchor.fraction == 0, "Failed PDF page inherited an unrelated old page's progress");
    if (clearNotice) {
      model.comicPageBy(1);
      scene.pump();
      ThemePaintCapture failedStatus;
      ReadingModel::require(scene.app->tree().frame([&] {
        ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.status.node(), failedStatus),
                              "PDF failure status paint");
      }),
                            "PDF failure status frame");
      check(failedStatus.contains("Page preparation failed") && !failedStatus.contains("Loading"),
            "A no-op next-page command must not turn a persistent PDF error into false loading");
    }
    pages->fail = false;
    model.pageChanged = true;
    scene.pump();
    ThemePaintCapture retryLoading;
    ReadingModel::require(scene.app->tree().frame([&] {
      ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.status.node(), retryLoading),
                            "PDF retry loading status paint");
    }),
                          "PDF retry loading status frame");
    check(retryLoading.contains("Loading page 3/3") && !retryLoading.contains("failed"),
          "PDF retry admission must replace its old error status with real loading");
    scene.settle();
    check(model.comicReady && paintPage(scene).images != old.images && model.comicView.offsetY == 0,
          "PDF retry must commit its own pixels and top anchor");
    check(model.notice.empty(), "Successful PDF retry retained a stale preparation failure notice");
    ThemePaintCapture retriedStatus;
    ReadingModel::require(scene.app->tree().frame([&] {
      ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.status.node(), retriedStatus),
                            "PDF retry status paint");
    }),
                          "PDF retry status frame");
    check(retriedStatus.contains("page 3/3") && !retriedStatus.contains("failed") && !retriedStatus.contains("Loading"),
          "Committed PDF retry must show its current page without stale loading/failure");
    model.notice = "Unrelated reader notice";
    model.pageChanged = true;
    scene.settle();
    check(model.notice == "Unrelated reader notice", "A page commit must preserve unrelated Reader notices");
    model.notice.clear();

    // A new book invalidates the old visible owner even if the user requests its
    // second page before its first preparation finishes.
    ++model.bookGeneration;
    model.comicPage = 0;
    model.pageSource =
      ReadingModel::require(createPortalsPage(model.comic, 0, book.root, book.raster), "new book page");
    model.pageChanged = true;
    model.comicReady = false;
    scene.pump();
    check(paintPage(scene).images.empty(), "New book must discard old-book pixels before its first commit");
    model.comicPageBy(1);
    scene.pump();
    check(paintPage(scene).images.empty(), "A same-book follow-up must not revive discarded previous-book pixels");
    scene.settle();
    check(model.comicReady && paintPage(scene).images.size() == 1, "New book follow-up page did not commit");
  }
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
  check(book.model->comicReady && book.model->comicPlacement && !book.model->comicPlacement->atBottom,
        "Space shortcut fixture needs accepted overflowing geometry");
  const auto page = book.model->comicPage;
  check(ReadingModel::require(scene.scene->input(*scene.app, TextInputEvent{U' '}), "Reading space input") &&
          book.model->pendingPan.y > 0 && book.model->comicPage == page,
        "Existing Space shortcut no longer scrolls the reading viewport");
  scene.settle();
  check(book.model->comicReady && book.model->comicPage == page && book.model->comicPlacement->pan.y > 0,
        "Space must commit viewport scrolling instead of turning the raster page");
}

void keymapFocusAndSequences(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  ReaderKeymap keys(KeymapProfile::VIM);
  std::vector<std::string> invoked;
  SceneFixture scene(book, &keys, [&](std::string_view command) {
    invoked.emplace_back(command);
  });
  scene.settle();
  ReadingModel::require(scene.chrome->pane.focus(), "Focus keymap fixture");
  const auto input = [&](InputEvent event) {
    const auto consumed = ReadingModel::require(scene.scene->input(*scene.app, event), "Keymap scene input");

    if (!consumed) {
      ReadingModel::require(scene.app->router().dispatch(event), "Keymap editor routing");
    }

    return consumed;
  };

  check(input(TextInputEvent{U'j'}) && invoked == std::vector<std::string>{"down"},
        "Vim reading key did not invoke the semantic action");
  input(TextInputEvent{U'g'});
  input(TextInputEvent{U'g'});
  check(invoked.back() == "beginning" && invoked.size() == 2, "Vim gg did not execute exactly once");
  input(TextInputEvent{U'G', {.shift = true}});
  check(invoked.back() == "ending", "Native uppercase G lost its case distinction");

  input(TextInputEvent{U'g'});
  scene.search->show();
  check(!input(TextInputEvent{U'g'}), "Pending reading prefix swallowed search text after a focus change");
  for (const auto ch : {U'j', U'k', U'n', U'N', U'G'})
    input(TextInputEvent{ch});
  check(scene.search->bar.text().get().value_or("") == "gjknNG", "Navigation bindings corrupted search text");
  check(input(KeyEvent{.key = InputKey::ESCAPE}), "Search Escape did not retain its editor behavior");

  ReadingModel::require(scene.chrome->pane.focus(), "Restore keymap fixture focus");
  input(TextInputEvent{U'g'});
  scene.size = {82, 25};
  scene.pump();
  const auto beforeResize = invoked.size();
  input(TextInputEvent{U'g'});
  check(invoked.size() == beforeResize, "Resize completed a stale key sequence");
  input(KeyEvent{.key = InputKey::ESCAPE});
  input(TextInputEvent{U'g'});
  input(TextInputEvent{U'j'});
  check(invoked.size() == beforeResize, "Mismatching key escaped a cancelled prefix");

  scene.chrome->showContents(*scene.app);
  scene.settle();
  book.model->tocIndex = 0;
  input(TextInputEvent{U'j'});
  check(book.model->tocIndex == 1, "Vim list key did not route to the focused contents list");
  input(TextInputEvent{U'k'});
  check(book.model->tocIndex == 0, "Vim list key moved the reading viewport instead of the list");
  check(input(KeyEvent{.key = InputKey::DOWN, .modifiers = {.shift = true}}) && book.model->tocIndex == 0,
        "A modified navigation key escaped the keymap and reached a widget default");
  input(TextInputEvent{U'g'});
  check(!input(KeyEvent{.key = InputKey::TAB}), "Pending navigation consumed focus traversal");
}

void keymapReloadAndRecovery(const std::filesystem::path &fixture) {
  StateDirectory state;
  ModelFixture book(fixture);
  ReaderOptions options;
  options.stateDirectory = state.path;
  const auto file = state.path / "keymap.xml";
  const auto write = [&](std::string_view bytes) {
    std::ofstream(file) << bytes;
  };

  write("<keymap version=\"1\" profile=\"vim\"/>");
  KeymapSelection selection(options);
  selection.reload(*book.model, false);
  check(selection.keys.profile() == KeymapProfile::VIM, "Implicit keymap did not select its profile");
  selection.keys.feed(TextInputEvent{U'g'}, KeymapContext::READING);
  write("<keymap version=\"1\" profile=\"emacs\"/>");
  selection.reload(*book.model);
  check(selection.keys.profile() == KeymapProfile::EMACS &&
          !selection.keys.feed(TextInputEvent{U'g'}, KeymapContext::READING).consumed,
        "Reload retained the old profile or pending prefix");
  write("<keymap version=\"1\" profile=\"vim\"><bind command=\"typo\" context=\"reading\" keys=\"z\"/></keymap>");
  selection.reload(*book.model);
  check(selection.keys.profile() == KeymapProfile::STANDARD && book.model->notice.find("fallback") != std::string::npos,
        "Invalid reload did not publish a recoverable Standard fallback");
  const auto readCustom = [&] {
    std::ifstream input(file, std::ios::binary);

    return std::string(std::istreambuf_iterator<char>(input), {});
  };
  const auto customBefore = readCustom();
  selection.select(KeymapProfile::VIM, *book.model);
  check(selection.keys.profile() == KeymapProfile::VIM, "Settings did not apply Vim immediately");
  const auto customAfter = readCustom();
  check(customAfter == customBefore, "Settings overwrote the custom keymap");
  selection.keys.feed(TextInputEvent{U'g'}, KeymapContext::READING);
  selection.select(KeymapProfile::EMACS, *book.model);
  check(selection.keys.profile() == KeymapProfile::EMACS &&
          !selection.keys.feed(TextInputEvent{U'g'}, KeymapContext::READING).consumed,
        "Selecting a profile retained an old prefix");
  KeymapSelection restored(options);
  restored.reload(*book.model, false);
  check(restored.keys.profile() == KeymapProfile::EMACS,
        "Settings choice did not survive restart or override implicit XML");
  restored.reload(*book.model);
  check(restored.keys.profile() == KeymapProfile::EMACS, "Reload unexpectedly switched back to implicit XML");
  options.keymap = KeymapProfile::VIM;
  KeymapSelection cliOverride(options);
  cliOverride.reload(*book.model, false);
  check(cliOverride.keys.profile() == KeymapProfile::VIM, "Explicit profile did not override persisted choice");
  cliOverride.select(KeymapProfile::STANDARD, *book.model);
  check(cliOverride.keys.profile() == KeymapProfile::STANDARD, "Settings did not override CLI in this session");
  options.keymap.reset();
  KeymapSelection afterCli(options);
  afterCli.reload(*book.model, false);
  check(afterCli.keys.profile() == KeymapProfile::STANDARD, "Settings change after CLI did not persist");
  write("<keymap version=\"1\" profile=\"emacs\"/>");
  options.keymapFile = file;
  KeymapSelection customOverride(options);
  customOverride.reload(*book.model, false);
  check(customOverride.keys.profile() == KeymapProfile::EMACS, "Explicit XML did not override the saved profile");
  options.keymapFile.clear();
  const auto selectedFile = state.path / "keymap-selection.xml";
  std::ofstream(selectedFile) << "<keymap version=\"1\" profile=\"invalid\"/>";
  KeymapSelection corrupt(options);
  corrupt.reload(*book.model);
  check(corrupt.keys.profile() == KeymapProfile::STANDARD && book.model->notice.find("fallback") != std::string::npos,
        "Invalid persisted choice did not use recoverable Standard fallback");
  std::filesystem::remove(selectedFile);
  std::filesystem::create_directory(selectedFile);
  std::ofstream(selectedFile / "sentinel") << "keep";
  selection.select(KeymapProfile::VIM, *book.model);
  check(selection.keys.profile() == KeymapProfile::VIM && book.model->notice.find("not saved") != std::string::npos &&
          std::filesystem::exists(selectedFile / "sentinel"),
        "Failed persistence did not retain the active selection and old destination");
  std::filesystem::remove(selectedFile / "sentinel");
  std::filesystem::remove(selectedFile);

  options.keymap = KeymapProfile::EMACS;
  KeymapSelection explicitProfile(options);
  explicitProfile.reload(*book.model);
  check(explicitProfile.keys.profile() == KeymapProfile::EMACS, "Explicit profile did not bypass the invalid file");
  options.keymap.reset();
  options.state = false;
  KeymapSelection disabledState(options);
  disabledState.reload(*book.model);
  check(disabledState.keys.profile() == KeymapProfile::STANDARD && disabledState.file.empty(),
        "No-state still inspected implicit keymap.xml");
  disabledState.select(KeymapProfile::VIM, *book.model);
  check(disabledState.keys.profile() == KeymapProfile::VIM && !std::filesystem::exists(selectedFile),
        "No-state selection did not apply in memory or wrote a preference");
  options.keymapFile = file;
  KeymapSelection explicitFile(options);
  check(explicitFile.file == file && !explicitFile.implicit, "No-state discarded the explicit input file");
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
  check(model.comicPage == 2 && !model.comicReady && model.pendingComicFraction == 0,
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

void cardAdmissionFallback(const std::filesystem::path &path) {
  ModelFixture book(path);
  const auto originalDocument = book.model->document;
  const auto oldCardSource = book.model->cardTextSdk->source();
  auto state = std::make_shared<BookCardState>();
  state->generation = 1;
  state->details.metadata.title = "Budget admission card";
  state->details.description = "Metadata remains readable when the optional cover cannot be admitted.";
  state->details.cover = Resource{{1, 2, 3}, "image/png"};
  book.model->cardState = state;
  book.model->cardVisible = true;
  const auto usage = book.root->usage();
  const auto capacity = book.root->options().maxConsumers;
  check(capacity > usage.consumers, "No remaining admission capacity in fixture");
  auto pressure = ReadingModel::require(book.root->reserve({.consumers = capacity - usage.consumers - 1}),
                                        "controlled card admission pressure");
  book.model->rebuildCard();
  check(!book.model->cardCoverError.empty(), "Cover admission failure was not reported");
  check(book.model->cardCoverSdk->source() == book.model->emptyCardSdk->source(),
        "Cover fallback did not reuse the admitted empty source");
  check(book.model->cardTextSdk->document()->blocks.size() > 2 && book.model->document == originalDocument,
        "Cover admission failure lost metadata or replaced the reading book");
  book.model->closeCard();
  book.model->rebuildCard();
  check(book.model->cardTextSdk->source() == book.model->emptyCardSdk->source() &&
          book.model->cardCoverSdk->source() == book.model->emptyCardSdk->source(),
        "Closing details allocated another source instead of releasing both models");
  check(book.root->usage().consumers <= capacity, "Card source consumer capacity was exceeded");
}
} // namespace

void catalogueSaveCompletionIdentity(const std::filesystem::path &path) {
  ModelFixture fixture(path);
  auto &model = *fixture.model;
  model.catalogueEditor = true;
  model.catalogueSavePending = true;
  model.catalogueSaveTicket = 2;

  OpdsState oldFailure;
  oldFailure.saveTicket = 1;
  oldFailure.error = "Old invalid URL";
  check(!model.completeCatalogueSave(oldFailure) && model.catalogueSavePending && model.catalogueEditor,
        "Old failed Save dismissed a newer draft");
  oldFailure.error.clear();
  oldFailure.savedCatalogueId = 1;
  check(!model.completeCatalogueSave(oldFailure) && model.catalogueSavePending && model.catalogueEditor,
        "Old successful Save dismissed a newer draft");

  OpdsState completed;
  completed.saveTicket = 2;
  completed.savedCatalogueId = 42;
  completed.busy = true;
  check(!model.completeCatalogueSave(completed) && model.catalogueEditor, "Busy Save closed its editor");
  completed.busy = false;
  check(model.completeCatalogueSave(completed) && !model.catalogueEditor && !model.catalogueSavePending,
        "Matching Save did not complete its own editor");
}

void chooserBatchIntents(const std::filesystem::path &path) {
  ModelFixture book(path);
  SceneFixture scene(book, nullptr, {}, true);
  scene.settle();
  ReadingModel::require(scene.chrome->pane.focus(), "fixture reading focus");
  ReadingModel::require(scene.chrome->bookChooser.open(), "fixture first chooser");
  ReadingModel::require(scene.chrome->bookChooser.cancel(), "fixture chooser Escape");
  scene.chrome->chooserFocusPending = true;
  // The next Ctrl+O may be dispatched before afterDispatch services the close.
  ReadingModel::require(scene.chrome->bookChooser.open(), "fixture next chooser");
  int opened{};
  scene.chrome->openBook = [&](const std::filesystem::path &selected) {
    check(selected == path, "Deferred chooser intent lost its owning native path");
    ++opened;
  };
  scene.chrome->pendingOpen = path;
  scene.chrome->serviceInput(*scene.app);
  check(scene.chrome->bookChooser.opened() && scene.chrome->chooserFocusPending && opened == 0,
        "A previous close applied focus/book intents inside a newer modal");
  ReadingModel::require(scene.chrome->bookChooser.cancel(), "fixture next chooser cancel");
  scene.chrome->serviceInput(*scene.app);
  check(!scene.chrome->chooserFocusPending && opened == 1 && !scene.chrome->pendingOpen,
        "Closing the last modal did not service deferred intents exactly once");
  check(ReadingModel::require(scene.app->router().focused(), "fixture restored focus") ==
          Node<Widget>(scene.chrome->pane.node()),
        "Chooser cancellation did not restore reading focus");
  ReadingModel::require(scene.chrome->bookChooser.open(), "fixture surface chooser");
  ReadingModel::require(scene.chrome->bookChooser.cancel(), "fixture surface chooser cancel");
  scene.chrome->chooserFocusPending = true;
  scene.chrome->toggle(*scene.app);
  scene.chrome->serviceInput(*scene.app);
  check(scene.chrome->commandsVisible() &&
          ReadingModel::require(scene.app->router().focused(), "fixture changed surface focus") ==
            Node<Widget>(scene.chrome->menu.node()),
        "A previous chooser close focused a hidden reading pane after a later command");
}

void documentLinkAddresses() {
  StateDirectory state;
  const auto path = state.path / "addresses.md";

  std::ofstream(path) << "# Heading\n\n[Website](https://example.org/a?x=1&amp;y=2) "
                         "[Local](other.md#part) [Here](#heading)\n";
  ModelFixture book(path);
  SceneFixture scene(book, nullptr, {}, false, true);

  scene.size = {32, 30};
  scene.settle();
  const auto document = book.model->document;
  const auto origin = book.model->currentText;

  check(book.model->sdk->linkCount() == 3, "Address inspector fixture lost retained links");
  scene.chrome->showDocumentLinks();
  scene.settle();
  check(scene.chrome->documentLinks.opened().value_or(false) && scene.chrome->documentLinkIndex == 0,
        "Address inspector did not open on its first link");
  check(scene.chrome->documentLinkAddress.text().get().value_or("") == "https://example.org/a?x=1&y=2",
        "Address inspector changed the retained web URI");
  ReadingModel::require(scene.chrome->documentLinkAddress.focus(), "Focus readonly address");
  check(ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::DOWN}), "Next address"),
        "Down must navigate the address inspector");
  check(scene.chrome->documentLinkIndex == 1 &&
          scene.chrome->documentLinkAddress.text().get().value_or("") == "other.md#part",
        "Relative document address was lost or resolved during inspection");
  (void)ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::UP}), "Previous address");
  check(scene.chrome->documentLinkIndex == 0 && book.model->document == document && book.model->currentText == origin,
        "Inspecting addresses changed the document or reading position");
  (void)ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::ESCAPE}), "Close addresses");
  check(!scene.chrome->documentLinks.opened().value_or(true), "Escape did not close the address inspector");
}

void documentInfoEscape(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  SceneFixture scene(book, nullptr, {}, false, true);
  scene.settle();
  ReadingModel::require(scene.chrome->documentInfo.open().result(), "Open document information");
  scene.settle();
  ReadingModel::require(scene.chrome->documentInfoPath.focus(), "Focus readonly document path");
  (void)ReadingModel::require(
    scene.scene->input(*scene.app, KeyEvent{.key = InputKey::ESCAPE, .action = KeyAction::RELEASE}),
    "Escape release in readonly path");
  check(scene.chrome->documentInfo.opened().value_or(false), "Escape release must not dismiss document information");
  (void)ReadingModel::require(
    scene.scene->input(*scene.app, KeyEvent{.key = InputKey::ESCAPE, .modifiers = {.control = true}}),
    "Modified Escape in readonly path");
  check(scene.chrome->documentInfo.opened().value_or(false), "Modified Escape must not dismiss document information");
  check(ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::ESCAPE}),
                              "Escape in readonly document path"),
        "Document info must consume plain Escape");
  check(!scene.chrome->documentInfo.opened().value_or(true),
        "Escape must dismiss document information from its readonly path");
}

void optionalGraphicFontControls(const std::filesystem::path &fixture) {
  {
    ModelFixture book(fixture);
    SceneFixture scene(book);
    scene.afterDispatch();
  }

#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
  const auto checkControls = [&](bool formula, bool labels) {
    ModelFixture book(fixture);
    SceneFixture scene(book, nullptr, {}, false, false, true);
    if (formula)
      scene.chrome->settingsFormulaFont = scene.settingsFirst;
    if (labels)
      scene.chrome->settingsLabelFont = scene.settingsSecond;
    book.model->viewOptions.formulaFont = GraphicFont::SANS;
    book.model->viewOptions.labelFont = GraphicFont::MONO;
    scene.afterDispatch();
#if READER_ENABLE_NATIVE_MATH
    if (formula)
      check(scene.settingsFirst.text().get().value_or("") == "Sans", "Formula font caption must update");
#endif
#if READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
    if (labels)
      check(scene.settingsSecond.text().get().value_or("") == "Mono", "Label font caption must update");
#endif
    book.model->viewOptions.formulaFont = GraphicFont::MONO;
    book.model->viewOptions.labelFont = GraphicFont::SANS;
    scene.afterDispatch();
#if READER_ENABLE_NATIVE_MATH
    if (formula)
      check(scene.settingsFirst.text().get().value_or("") == "Mono", "Formula font caption must refresh");
#endif
#if READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS
    if (labels)
      check(scene.settingsSecond.text().get().value_or("") == "Sans", "Label font caption must refresh");
#endif
  };
  checkControls(false, false);
  checkControls(true, false);
  checkControls(false, true);
  checkControls(true, true);
#endif
}

void settingsArrowFocus(const std::filesystem::path &fixture) {
  ModelFixture book(fixture);
  SceneFixture scene(book, nullptr, {}, false, false, true);
  scene.settle();
  ReadingModel::require(scene.chrome->settingsDialog.open().result(), "Open Settings fixture");
  scene.settle();
  ReadingModel::require(scene.settingsFirst.focus(), "Focus first Settings button");

  const auto input = [&](KeyEvent event) {
    const auto consumed = ReadingModel::require(scene.scene->input(*scene.app, event), "Settings host input");

    if (!consumed) {
      ReadingModel::require(scene.app->router().dispatch(event), "Settings default routing");
    }

    scene.settle();

    return consumed;
  };
  const auto focused = [&] {
    return ReadingModel::require(scene.app->router().focused(), "Settings focused control");
  };
  const auto offset = [&] {
    return ReadingModel::require(scrollAreaLayout(scene.app->tree(), scene.settingsScroll.node()),
                                 "Settings scroll observation")
      .verticalOffset.raster;
  };

  check(!input(KeyEvent{.key = InputKey::DOWN, .action = KeyAction::RELEASE}) &&
          focused() == Node<Widget>(scene.settingsFirst.node()),
        "Arrow release changed Settings focus");
  check(!input(KeyEvent{.key = InputKey::DOWN, .modifiers = {.control = true}}) &&
          focused() == Node<Widget>(scene.settingsFirst.node()),
        "Modified arrow changed Settings focus");
  check(input(KeyEvent{.key = InputKey::DOWN}) && focused() == Node<Widget>(scene.settingsSecond.node()),
        "Settings Down must skip labels and disabled controls");
  check(input(KeyEvent{.key = InputKey::UP}) && focused() == Node<Widget>(scene.settingsFirst.node()),
        "Settings Up must traverse backward");
  input(KeyEvent{.key = InputKey::TAB});
  check(focused() == Node<Widget>(scene.settingsSecond.node()), "Settings Tab traversal regressed");
  const auto before = offset();
  check(input(KeyEvent{.key = InputKey::DOWN}) && focused() == Node<Widget>(scene.settingsLast.node()),
        "Settings Down must reach the offscreen control");
  check(offset() > before, "Settings focus traversal must reveal the offscreen control");
  input(KeyEvent{.key = InputKey::ENTER});
  check(scene.settingsActivations == 1, "Settings Enter must activate the focused button once");
  input(KeyEvent{.key = InputKey::UP});
  check(focused() == Node<Widget>(scene.settingsSecond.node()) && offset() < before + 20,
        "Settings Up must return focus and reveal the earlier control");

  ReadingModel::require(scene.chrome->documentInfo.open().result(), "Open nested Settings dialog");
  scene.settle();
  ReadingModel::require(scene.chrome->documentInfoPath.focus(), "Focus nested readonly control");
  check(!input(KeyEvent{.key = InputKey::DOWN}) && focused() == Node<Widget>(scene.chrome->documentInfoPath.node()),
        "Settings translated arrows while another modal was topmost");
  input(KeyEvent{.key = InputKey::ESCAPE});
  check(!scene.chrome->documentInfo.opened().value_or(true) && scene.chrome->settingsDialog.opened().value_or(false),
        "Nested Escape must preserve Settings");
  input(KeyEvent{.key = InputKey::ESCAPE});
  check(!scene.chrome->settingsDialog.opened().value_or(true), "Settings Escape dismissal regressed");
}

void widthModeKeyboard(const std::filesystem::path &fixture) {
  StateDirectory files;
  StateDirectory state;
  const auto source = files.path / "keyboard-width.cpp";
  std::ofstream(source) << "int width = 42;\n";
  ModelFixture book(fixture, state.path);
  auto &model = *book.model;
  model.selectSourceWidth(SourceWidthMode::COLUMN);
  ReaderKeymap keys;
  unsigned calls{};
  SceneFixture scene(book, &keys, [&](std::string_view command) {
    if (command == "width-mode") {
      ++calls;
      model.cycleWidthMode();
    }
  });
  scene.settle();
  ReadingModel::require(scene.chrome->pane.focus(), "Focus width fixture");
  model.selectPageLayout(PageLayout::TWO_PAGES);

  const auto input = [&] {
    check(
      ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::F5, .modifiers = {.shift = true}}),
                            "Width command input"),
      "Width gesture must be consumed by ReaderScene");
    scene.settle();
  };

  input();
  check(calls == 1 && model.viewOptions.readingWidth == ReadingWidthMode::FULL_WIDTH &&
          model.viewOptions.sourceWidth == SourceWidthMode::COLUMN,
        "Reading width gesture changed the wrong setting");
  input();
  check(model.viewOptions.readingWidth == ReadingWidthMode::COLUMN, "Reading width gesture must cycle back to column");
  model.selectReadingWidth(ReadingWidthMode::FULL_WIDTH);
  model.open(source);
  scene.settle();
  ReadingModel::require(scene.chrome->pane.focus(), "Focus source width fixture");
  for (const auto mode : {SourceWidthMode::FULL_WIDTH, SourceWidthMode::NO_WRAP, SourceWidthMode::COLUMN}) {
    input();
    check(model.viewOptions.sourceWidth == mode && model.viewOptions.readingWidth == ReadingWidthMode::FULL_WIDTH &&
            model.pageLayout == PageLayout::TWO_PAGES,
          "Source width cycle changed reading width or page layout");
  }
  input();
  ModelFixture reopened(fixture, state.path);
  check(reopened.model->viewOptions.readingWidth == ReadingWidthMode::FULL_WIDTH &&
          reopened.model->viewOptions.sourceWidth == SourceWidthMode::FULL_WIDTH,
        "Width shortcut choices must survive restart");
  const auto saved = model.viewOptions;
  book.paged();
  model.cycleWidthMode();
  check(model.viewOptions == saved && !model.widthModeAvailable(), "Fixed pages must not change text width settings");
}

void markdownSwitchConsumerPressure(const std::filesystem::path &fixture) {
  StateDirectory files;
  const auto path = files.path / "consumer-pressure.md";
  std::ofstream(path, std::ios::binary) << "# Header\n\n```cpp\nint value = 42;\n```\n\n```python\ndef sample(): "
                                           "return 73\n```\n\n```sql\nSELECT 91;\n```\n";
  ModelFixture book(fixture, {}, {}, {}, false, SyntaxMode::AUTO);
  book.model->open(path);
  const auto inertPage = book.model->pageSource;
  const auto maximum = book.root->options().maxConsumers;
  const auto before = book.root->usage().consumers;
  check(before <= maximum - 2, "Fixture needs two consumer slots for atomic Markdown replacement");
  auto pressure =
    ReadingModel::require(book.root->reserve({.consumers = maximum - 2 - before}), "Scene-like consumer pressure");
  {
    auto raw = TextFileSource::file(path, book.root);
    auto staged = ReadingModel::require(PortalsDocument::create(std::make_unique<Document>(), book.root, book.raster),
                                        "Staged empty source document");
    check(book.root->usage().consumers == maximum, "Replacement owners must exhaust the original consumer quota");
    const auto duplicate = createPortalsPage({}, 0, book.root, book.raster);
    check(!duplicate && duplicate.error() == SourceError::WOULD_BLOCK,
          "Duplicate inert image source reproduces typed consumer admission failure");
  }
  book.model->open(path, book.model->viewEncoding(), DelimitedView::TEXT);
  check(book.model->textFile && book.model->pageSource == inertPage,
        "Source switch must reuse the existing inert image source under scene pressure");
  book.model->open(path, book.model->viewEncoding(), DelimitedView::TABLE);
  check(!book.model->textFile && book.model->pageSource == inertPage,
        "Reading switch must retain the inert source without raising the consumer limit");
  book.paged(BookFormat::PDF);
  const auto realPage = book.model->pageSource;
  pressure = {};
  book.model->open(path);
  check(book.model->pageSource != realPage, "A real fixed-page source must never be reused for a text document");
}

void documentViewOptions(const std::filesystem::path &fixture) {
  StateDirectory files;
  StateDirectory state;
  const auto path = files.path / "view-options.md";
  std::ofstream(path) << "# Display options\n\nLONG_BEGIN " << std::string(135, 'x')
                      << " LONG_END\n\n```cpp\nreturn 42;\n```\n";
  ModelFixture book(fixture, state.path, {}, {}, true, SyntaxMode::AUTO);
  auto &model = *book.model;
  check(model.viewOptions == DocumentViewPreferences{}, "Display indicators must default off");
  model.open(path);
  model.selectPageLayout(PageLayout::TWO_PAGES);
  model.open(path, model.viewEncoding(), DelimitedView::TEXT);
  SceneFixture scene(book);
  scene.size = {200, 36};
  scene.settle();
  auto status = [&] {
    return ReadingModel::require(documentViewStatus(scene.app->tree(), scene.chrome->pane.bounded.node()),
                                 "Source display status");
  };
  check(scene.boundedWidth >= 190, "Source view retained the reading-column width cap");
  check(status().effectiveColumnCount == 1, "Source view must not inherit the two-page reading layout");
  const auto anchor = status().byteOffset;
  const auto source = model.textFile->source();
  model.viewOptions.sourceLineNumbers = true;
  model.viewOptions.readingFocusMarker = true;
  model.saveViewOptions();
  scene.settle();
  check(status().byteOffset == anchor && model.textFile->source() == source,
        "Display toggle replaced source or moved byte anchor");
  check(DocumentViewPreferenceStore(state.path).load() == DocumentViewPreferences{true, true},
        "Live options were not persisted");
  model.viewOptions.sourceLineNumbers = false;
  model.saveViewOptions();
  scene.settle();
  check(status().byteOffset == anchor && model.viewOptions.readingFocusMarker,
        "Independent number toggle changed marker or anchor");
  scene.size = {48, 28};
  scene.settle();
  check(scene.boundedWidth <= 48 && status().byteOffset == anchor, "Narrow source resize lost the source anchor");
  ModelFixture reopened(fixture, state.path);
  check(reopened.model->viewOptions == DocumentViewPreferences{false, true}, "Display choices did not survive restart");
  ModelFixture noState(fixture);
  check(noState.model->viewOptions == DocumentViewPreferences{}, "No-state session inherited saved display choices");
  check(model.pageLayout == PageLayout::TWO_PAGES, "Source display changed saved reading layout");
}

void independentDocumentWidths(const std::filesystem::path &fixture) {
  StateDirectory files;
  StateDirectory state;
  const auto markdown = files.path / "width.md";
  const auto code = files.path / "width.cpp";
  std::ofstream(markdown) << "# Width\n\n"
                          << std::string(500, 'x')
                          << "\n\n| Name | Details |\n| --- | --- |\n| Book | Long details for a table cell |\n";
  std::ofstream(code) << "ABCDEFGHIJKL " << std::string(500, 'x') << " TAIL\nreturn 42;\n";
  ModelFixture book(fixture, state.path, 40, {}, true, SyntaxMode::AUTO);
  auto &model = *book.model;
  model.open(markdown);
  SceneFixture scene(book);
  scene.size = {200, 36};
  scene.settle();
  const auto readingOwner = model.sdk->source();
  for (const auto layout : {PageLayout::ONE_PAGE, PageLayout::TWO_PAGES}) {
    model.selectPageLayout(layout);
    model.selectReadingWidth(ReadingWidthMode::COLUMN);
    scene.settle();
    const auto anchor = model.currentText;
    check(scene.readingWidth == documentViewportColumns(40, layout == PageLayout::TWO_PAGES ? 2 : 1),
          "Column reading must retain per-page configured width");
    const auto columnTableWidth = model.sdk->presentation().tableViewportColumns;
    model.selectReadingWidth(ReadingWidthMode::FULL_WIDTH);
    scene.settle();
    const auto status = ReadingModel::require(
      mixedDocumentViewStatus(scene.app->tree(), scene.chrome->pane.text.node()), "Full reading width status");
    check(scene.readingWidth >= 190 && status.effectiveColumnCount == (layout == PageLayout::TWO_PAGES ? 2 : 1),
          "Full reading width must retain the selected one/two-page layout");
    check(model.currentText && anchor && model.currentText->position == anchor->position &&
            model.sdk->source() == readingOwner,
          "Reading width must preserve logical anchor and source owner across table revisions");
    check(model.sdk->presentation().tableViewportColumns > columnTableWidth,
          "Full reading width must expand table geometry per page");
  }
  model.open(code);
  scene.settle();
  auto status = [&] {
    return ReadingModel::require(documentViewStatus(scene.app->tree(), scene.chrome->pane.bounded.node()),
                                 "Source width status");
  };
  const auto sourceOwner = model.textFile->source();
  const auto sourceAnchor = status().byteOffset;
  for (const auto mode : {SourceWidthMode::COLUMN, SourceWidthMode::FULL_WIDTH, SourceWidthMode::NO_WRAP}) {
    model.selectSourceWidth(mode);
    scene.settle();
    check((mode == SourceWidthMode::COLUMN ? scene.boundedWidth == 40 : scene.boundedWidth >= 190) &&
            status().effectiveColumnCount == 1,
          "Source width must be independent of saved two-page reading");
    check(status().byteOffset == sourceAnchor && model.textFile->source() == sourceOwner &&
            status().codeLanguage == "cpp",
          "Source width must preserve byte anchor, owner and syntax profile");
  }
  ReadingModel::require(scene.chrome->pane.bounded.focus(), "Focus no-wrap source");
  const auto paint = [&] {
    TextCapture captured;
    ReadingModel::require(scene.app->tree().frame([&] {
      ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.bounded.node(), captured),
                            "No-wrap source paint");
    }),
                          "No-wrap paint frame");
    return captured;
  };
  check(paint().contains("ABCDEFGHIJKL"), "No-wrap source must start at horizontal column zero");
  (void)ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::RIGHT}), "No-wrap Right route");
  scene.settle();
  check(!paint().contains("ABCDEFGHIJKL") && status().byteOffset == sourceAnchor,
        "Plain Right must pan source horizontally without moving byte anchor");
  (void)ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::LEFT}), "No-wrap Left route");
  scene.settle();
  check(paint().contains("ABCDEFGHIJKL"), "Plain Left must restore horizontal source origin");
  // Requested policy is not proof of an admitted viewport policy.
  model.selectSourceWidth(SourceWidthMode::FULL_WIDTH);
  check(
    ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::RIGHT}), "Pending wrap-back Right"),
    "Pending source policy must consume horizontal keys");
  check(model.notice == bounded_ui::BUSY_NOTICE && paint().contains("ABCDEFGHIJKL"),
        "Pending wrap-back must not pan the still-unwrapped viewport");
  scene.settle();
  model.selectSourceWidth(SourceWidthMode::NO_WRAP);
  check(
    ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::RIGHT}), "Pending no-wrap Right"),
    "Unadmitted no-wrap must consume horizontal keys");
  check(model.notice == bounded_ui::BUSY_NOTICE, "Unadmitted wrap policy must report busy");
  scene.settle();
  const auto replacement = files.path / "replacement.cpp";
  std::ofstream(replacement) << "REPLACEMENT " << std::string(300, 'y') << "\n";
  model.open(replacement);
  check(ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::RIGHT}),
                              "Pending source binding Right"),
        "Unbound source must consume horizontal keys");
  check(model.notice == bounded_ui::BUSY_NOTICE && paint().contains("ABCDEFGHIJKL"),
        "Queued new source must never pan the previous source viewport");
  scene.settle();
  model.selectSourceWidth(SourceWidthMode::COLUMN);
  model.viewOptions.sourceLineNumbers = true;
  model.saveViewOptions();
  scene.settle();
  check(scene.boundedWidth == model.boundedMaximumWidth() && scene.boundedWidth > 40,
        "Source column must allow the physical-line-number gutter");
  scene.size = {48, 28};
  scene.settle();
  check(scene.boundedWidth <= 48 && status().byteOffset == sourceAnchor && model.pageLayout == PageLayout::TWO_PAGES,
        "Narrow source must retain its anchor and independent reading page setting");
  ModelFixture reopened(fixture, state.path);
  check(reopened.model->viewOptions.readingWidth == ReadingWidthMode::FULL_WIDTH &&
          reopened.model->viewOptions.sourceWidth == SourceWidthMode::COLUMN,
        "Independent width choices must persist");
}

void namedBookmarks() {
  constexpr std::string_view CATALOGUE = "0123456789abcdef0123456789abcdef";
  StateDirectory files;
  StateDirectory state;
  const auto markdown = files.path / "named-bookmarks.md";
  std::string raw;

  for (unsigned index = 0; index < 32; ++index)
    raw += "Paragraph " + std::to_string(index) + " with **bold** text and an authored ending.\r\n\r\n";

  std::ofstream(markdown, std::ios::binary) << raw;

  const auto readFile = [](const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary);

    check(static_cast<bool>(input), "Bookmark evidence file is missing");

    return std::string(std::istreambuf_iterator<char>(input), {});
  };
  const auto rejects = [](auto action) {
    try {
      action();
    } catch (const ReaderError &) {
      return true;
    }

    return false;
  };
  const auto resolve = [&](ReadingModel &model, bool add, std::uint64_t publication) {
    model.requestNamedBookmarks(add);
    check(model.namedBookmarkLookup.has_value(), "Named bookmark request was not queued");

    LibraryState result;

    result.busy = false;
    result.resolveGeneration = model.namedBookmarkLookup->ticket;
    result.resolvePath = model.namedBookmarkLookup->book.path;
    result.catalogueIdentity = CATALOGUE;
    result.resolvedBook.emplace();
    result.resolvedBook->id = publication;
    check(model.completeNamedBookmarkLookup(result) == !add, "Named bookmark completion intent was lost");
    check(!add || model.notice == "Bookmark added", "Named bookmark add failed after identity lookup");
    model.bookmarkUi->bookGeneration = model.bookGeneration;

    return model.listNamedBookmarks();
  };

  ModelFixture book(markdown, state.path);
  SceneFixture scene(book);

  scene.settle();
  check(book.model->canNamedBookmarks(true), "Initial accepted Markdown frame must admit bookmark capture");
  check(book.model->library->snapshot()->resolveGeneration == 0, "Cold fixture unexpectedly resolved a library path");

  // A directly opened book must start its lazy catalogue without first opening Library.
  book.model->requestNamedBookmarks(false);

  const auto firstTicket = book.model->namedBookmarkLookup->ticket;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  auto worker = book.model->library->snapshot();

  while (!worker->failed && worker->resolveGeneration != firstTicket && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    worker = book.model->library->snapshot();
  }

  check(!worker->failed && worker->resolveGeneration == firstTicket,
        "First bookmark lookup on a directly opened book did not start the catalogue worker");
  check(book.model->completeNamedBookmarkLookup(*worker), "Cold missing-match lookup did not prepare a path context");
  book.model->bookmarkUi->bookGeneration = book.model->bookGeneration;

  const auto saved = state.path / "bookmarks" / "bookmarks.xml";

  check(book.model->listNamedBookmarks().empty() && !std::filesystem::exists(saved),
        "Opening a missing bookmark list must not create or invent bookmark records");
  book.model->requestNamedBookmarks(true);

  LibraryState failed;

  failed.resolveGeneration = book.model->namedBookmarkLookup->ticket + 1;
  failed.resolvePath = book.model->sourcePath();
  check(!book.model->completeNamedBookmarkLookup(failed) && book.model->namedBookmarkLookup,
        "A mismatched catalogue ticket must not consume the pending bookmark request");
  --failed.resolveGeneration;
  failed.resolveError = "Fixture lookup unavailable";
  check(!book.model->completeNamedBookmarkLookup(failed) && !book.model->namedBookmarkLookup &&
          !std::filesystem::exists(saved),
        "Failed identity lookup must not write a captured bookmark");

  book.model->pendingReveal = ReadingModel::require(book.model->sdk->verifiedAnchor(5, 0), "Bookmark reading target");
  scene.settle();
  check(book.model->canNamedBookmarks(true), "Reading reveal must settle before capture");

  const auto reading = book.model->captureNamedBookmark();
  auto marks = resolve(*book.model, true, 11);

  check(marks.size() == 1 && reading.presentation.view == BookmarkView::READING && reading.position.textByteOffset &&
          !reading.position.sourceByteOffset && !reading.excerpt.empty(),
        "Named reading capture must preserve accepted canonical bytes and a bounded excerpt");

  const auto readingId = marks.front().id;

  book.model->open(markdown, TextEncoding::UTF8, DelimitedView::TEXT);
  scene.settle();

  const auto sourceByte = raw.find("Paragraph 12 ");

  check(book.model->textFile && sourceByte != std::string::npos &&
          boundedSeek(*book.model, scene.chrome->pane.bounded, sourceByte),
        "Named bookmark source target rejected");
  scene.settle();
  check(book.model->canNamedBookmarks(true) && book.model->currentSourceByte == sourceByte,
        "Source capture must use a real accepted byte seek");
  marks = resolve(*book.model, true, 11);
  check(marks.size() == 2 && marks.back().presentation.view == BookmarkView::SOURCE &&
          marks.back().position.sourceByteOffset == sourceByte && !marks.back().position.textByteOffset &&
          marks.back().presentation.encoding == TextEncoding::UTF8,
        "Named source capture lost representation or codec");

  const auto sourceId = marks.back().id;
  const auto beforeJumps = readFile(saved);

  book.model->jumpNamedBookmark(readingId);
  check(!book.model->textFile && book.model->document->format == BookFormat::MARKDOWN,
        "Reading bookmark must reopen the authored reading representation");
  scene.settle();

  const auto restoredReading = book.model->bookmark();

  check(restoredReading.anchor.block == reading.position.anchor.block &&
          restoredReading.textByteOffset == reading.position.textByteOffset && book.model->canNamedBookmarks(true),
        "Cross-representation reading restore must recover the accepted canonical mark");
  book.model->jumpNamedBookmark(sourceId);
  check(book.model->textFile && book.model->pendingSourceSeek == sourceByte,
        "Source bookmark must reopen source and queue its original byte target");
  scene.settle();
  check(book.model->currentSourceByte == sourceByte && book.model->canNamedBookmarks(true),
        "Cross-representation source target was not accepted");
  check(boundedSeek(*book.model, scene.chrome->pane.bounded, 0), "Named bookmark source origin rejected");
  scene.settle();
  book.model->jumpNamedBookmark(sourceId);
  scene.settle();
  check(book.model->currentSourceByte == sourceByte && readFile(saved) == beforeJumps,
        "Same-representation source restore must not rewrite saved bookmark records");

  const auto currentGeneration = book.model->bookGeneration;

  --book.model->bookmarkUi->bookGeneration;
  check(rejects([&] {
          book.model->renameNamedBookmark(sourceId, "Wrong generation");
        }) &&
          rejects([&] {
            book.model->eraseNamedBookmark(readingId);
          }) &&
          rejects([&] {
            book.model->jumpNamedBookmark(sourceId);
          }) &&
          readFile(saved) == beforeJumps,
        "Stale modal generation must reject mutation and restoration without writing");
  book.model->bookmarkUi->bookGeneration = currentGeneration;
  book.model->requestNamedBookmarks(true);

  LibraryState stale;

  stale.resolveGeneration = book.model->namedBookmarkLookup->ticket;
  stale.resolvePath = book.model->sourcePath();

  const auto other = files.path / "other.md";

  std::ofstream(other) << "A different publication.\n";
  book.model->open(other);
  scene.settle();
  check(book.model->bookGeneration != currentGeneration && !book.model->completeNamedBookmarkLookup(stale) &&
          readFile(saved) == beforeJumps,
        "A completion for the previous open book must not add its captured mark");

  const auto tableFile = files.path / "bookmarks.csv";

  {
    std::ofstream output(tableFile);

    for (unsigned index = 0; index < 80; ++index)
      output << "record" << index << ",value" << index << ",detail" << index << '\n';
  }

  StateDirectory tableState;
  ModelFixture tableBook(tableFile, tableState.path);
  SceneFixture tableScene(tableBook);

  tableScene.settle();
  check(tableBook.model->canNamedBookmarks(true), "Accepted table must admit bookmark capture");

  for (unsigned row = 0; row < 50; ++row)
    check(tableScene.chrome->pane.csv->input(*tableScene.app, KeyEvent{.key = InputKey::DOWN}),
          "Select bookmark record50");

  tableScene.settle();
  auto tableMarks = resolve(*tableBook.model, true, 22);

  check(tableMarks.size() == 1 && tableMarks[0].presentation.table && tableMarks[0].presentation.table->record == 50,
        "Table capture must store the selected logical record");

  const auto inWindowId = tableMarks.front().id;

  for (unsigned row = 0; row < 50; ++row)
    check(tableScene.chrome->pane.csv->input(*tableScene.app, KeyEvent{.key = InputKey::UP}), "Reset table selection");

  tableScene.settle();

  RowRange beforeReveal;

  ReadingModel::require(tableScene.app->tree().read(tableScene.chrome->pane.csv->view(),
                                                    [&](const auto &table) {
                                                      beforeReveal = table.visibleRange();
                                                    }),
                        "Named bookmark viewport before reveal");
  check(tableBook.model->csv->row == 0 && beforeReveal.first == 0 && beforeReveal.count < 51,
        "In-window bookmark must begin outside the accepted viewport");
  tableBook.model->jumpNamedBookmark(inWindowId);
  check(tableBook.model->pendingTableBookmark && tableBook.model->pendingTableBookmark->record == 50,
        "Table bookmark must be queued outside the widget borrow");
  tableScene.settle();

  RowRange visible;

  ReadingModel::require(tableScene.app->tree().read(tableScene.chrome->pane.csv->view(),
                                                    [&](const auto &table) {
                                                      visible = table.visibleRange();
                                                    }),
                        "Named table bookmark viewport");
  check(tableBook.model->csv->row == 50 && visible.first <= 50 && 50 - visible.first < visible.count,
        "An in-window bookmark outside the old viewport must reveal its selected row");
  check(tableScene.chrome->pane.csv->command(*tableScene.app, "next-page"), "Seek later bookmark window");
  tableScene.settle();

  for (unsigned row = 0; row < 6; ++row)
    check(tableScene.chrome->pane.csv->input(*tableScene.app, KeyEvent{.key = InputKey::DOWN}), "Select record70");

  for (unsigned column = 0; column < 2; ++column)
    check(tableScene.chrome->pane.csv->input(*tableScene.app, KeyEvent{.key = InputKey::RIGHT}),
          "Select table column2");

  tableScene.settle();
  tableMarks = resolve(*tableBook.model, true, 22);
  check(tableMarks.back().presentation.table && tableMarks.back().presentation.table->record == 70 &&
          tableMarks.back().presentation.table->column == 2,
        "Table capture lost its record/column identity");

  const auto tableId = tableMarks.back().id;

  tableBook.model->open(tableFile, TextEncoding::UTF8, DelimitedView::TEXT);
  tableScene.settle();
  (void)resolve(*tableBook.model, false, 22);
  tableBook.model->jumpNamedBookmark(tableId);
  check(tableBook.model->csv && !tableBook.model->textFile && tableBook.model->pendingTableBookmark &&
          tableBook.model->pendingTableBookmark->record == 70,
        "Table bookmark must reopen table and defer the target");
  tableScene.settle();

  const auto table = tableBook.model->csv;

  check(!tableBook.model->pendingTableBookmark && !table->bookmarkTarget && table->window &&
          table->row < table->window->rows().size() && table->window->rows()[table->row].ordinal == 70 &&
          table->column == 2,
        "Deferred table target must finish on its saved record and column");

  StateDirectory invalidState;
  ModelFixture invalidBook(tableFile, invalidState.path);
  SceneFixture invalidScene(invalidBook);

  invalidScene.settle();
  check(!invalidBook.model->csv->total, "Unknown EOF fixture must begin without an exact total");
  (void)resolve(*invalidBook.model, false, 33);

  BookmarkBook invalidContext;
  BookmarkPresentation invalidTarget;

  invalidContext.path = tableFile;
  invalidContext.managed = BookmarkManagedIdentity{std::string(CATALOGUE), 33};
  invalidContext.expectedSize = std::filesystem::file_size(tableFile);
  invalidContext.expectedModified = std::filesystem::last_write_time(tableFile).time_since_epoch().count();
  invalidTarget.view = BookmarkView::TABLE;
  invalidTarget.table = TableBookmarkPosition{10000, 0};

  const BookmarkStore invalidStore(invalidState.path / "bookmarks");
  const auto invalidId = invalidStore.add(invalidContext, "Beyond unknown EOF", "", {}, invalidTarget);
  const auto invalidFile = invalidState.path / "bookmarks" / "bookmarks.xml";
  const auto preserved = readFile(invalidFile);

  const auto priorWindow = invalidBook.model->csv->window;

  invalidBook.model->jumpNamedBookmark(invalidId);
  invalidScene.settle();
  check(!invalidBook.model->pendingTableBookmark && !invalidBook.model->csv->bookmarkTarget &&
          !invalidBook.model->csv->error.empty() && invalidBook.model->csv->window == priorWindow &&
          readFile(invalidFile) == preserved,
        "A bookmark beyond previously unknown EOF must retire its target, report failure and preserve saved state");
  invalidScene.settle();
  check(!invalidBook.model->csv->bookmarkTarget && readFile(invalidFile) == preserved,
        "Failed EOF bookmark must not retry or overwrite its saved record on later frames");
  std::cout << "Named bookmark lookup, logical restoration, generation and table target checks passed.\n";
}

void markdownRepresentations(const std::filesystem::path &fixture) {
  StateDirectory files;
  StateDirectory state;
  const auto path = files.path / "view.md";
  const std::string raw = "# Header\r\n\r\nA &amp; B\r\n\r\nSecond paragraph\r\n";
  std::ofstream(path, std::ios::binary) << raw;
  ModelFixture book(fixture, state.path, {}, {}, true, SyntaxMode::AUTO);
  book.model->open(path);
  check(book.model->document->format == BookFormat::MARKDOWN && !book.model->textFile, "Markdown default reading view");
  check(std::get<Paragraph>(book.model->document->blocks[1]).sourceByteOffset == raw.find("A &"),
        "CRLF physical source offset");
  book.model->currentText = *book.model->sdk->verifiedAnchor(1, 2);
  const auto original = book.model->bookmark();
  book.model->open(path, book.model->viewEncoding(), DelimitedView::TEXT);
  check(book.model->textFile && book.model->document->format == BookFormat::MARKDOWN, "Markdown bounded source view");
  check(book.model->boundedCodeProfile == portals::findCodeLanguage("markdown"), "Markdown shared syntax profile");
#ifdef _WIN32
  check(copyDocumentPath(std::string_view("bad\0path", 8)) == PathCopyResult::FAILED,
        "NUL path must not reach clipboard");
  check(copyDocumentPath("\xff") == PathCopyResult::FAILED, "Invalid UTF-8 must not reach clipboard");
#endif
  check(book.model->pendingSourceSeek == raw.find("A &"), "Reading to authored physical source mark");
  book.model->open(path, book.model->viewEncoding(), DelimitedView::TABLE);
  check(!book.model->textFile && book.model->bookmark().anchor.block == original.anchor.block &&
          book.model->bookmark().textByteOffset == original.textByteOffset,
        "Immediate roundtrip preserves a queued source anchor and exact canonical mark");

  check(book.model->viewEncoding() == TextEncoding::AUTO,
        "Presentation toggle must preserve the default AUTO bookmark profile");
  book.model->open(path, book.model->viewEncoding(), DelimitedView::TEXT);
  book.model->pendingSourceSeek.reset();
  book.model->currentSourceByte = raw.find("Second");
  book.model->open(path, book.model->viewEncoding(), DelimitedView::TABLE);
  check(book.model->bookmark().anchor.block == 2 && book.model->bookmark().textByteOffset == 0,
        "Moved source mark selects its authored reading paragraph");
  book.model->unsaved = true;
  book.model->save();
  book.model->open(path);
  check(book.model->bookmark().anchor.block == 2 && book.model->viewEncoding() == TextEncoding::AUTO,
        "Default reopen must restore the latest position after a mode toggle");

  ModelFixture plain(fixture, {}, {}, {}, false, SyntaxMode::OFF);
  plain.model->open(path);
  plain.model->open(path, TextEncoding::UTF8, DelimitedView::TEXT);
  check(!plain.model->boundedCodeProfile && plain.model->boundedLanguage == DocumentLanguage::PLAIN,
        "Syntax OFF must preserve plain Markdown source");
  Document nearby;
  nearby.blocks.emplace_back(ImageBlock{});
  Paragraph authored;
  authored.sourceByteOffset = 42;
  nearby.blocks.emplace_back(authored);
  nearby.blocks.emplace_back(ImageBlock{});
  nearby.blocks.emplace_back(Paragraph{});
  check(markdownSourceOffset(nearby, 0) == 42, "Opening image uses following authored paragraph");
  check(markdownSourceOffset(nearby, 2) == 42 && markdownSourceOffset(nearby, 3) == 42,
        "Image and synthetic paragraphs use preceding authored text");

  // Original byte marks include BOMs, CRLF contraction and surrogate pairs.
  for (const auto codec :
       {TextEncoding::UTF16_LE, TextEncoding::UTF16_BE, TextEncoding::UTF32_LE, TextEncoding::UTF32_BE}) {
    const bool wide = codec == TextEncoding::UTF32_LE || codec == TextEncoding::UTF32_BE;
    const bool little = codec == TextEncoding::UTF16_LE || codec == TextEncoding::UTF32_LE;
    std::string encoded;
    const auto unit = [&](std::uint32_t value, unsigned width) {
      for (unsigned byte = 0; byte < width; ++byte)
        encoded += static_cast<char>((value >> (8 * (little ? byte : width - byte - 1))) & 0xff);
    };
    const auto scalar = [&](char32_t cp) {
      if (!wide && cp > 0xffff) {
        unit(0xd800 + ((cp - 0x10000) >> 10), 2);
        unit(0xdc00 + ((cp - 0x10000) & 0x3ff), 2);
      } else {
        unit(cp, wide ? 4 : 2);
      }
    };
    scalar(0xfeff);
    for (const auto cp : std::u32string_view(U"# \U0001f600\r\n\r\n"))
      scalar(cp);
    const auto target = encoded.size();
    for (const auto cp : std::u32string_view(U"Target &amp; text\r\n"))
      scalar(cp);
    const auto encodedPath = files.path / (std::to_string(static_cast<unsigned>(codec)) + ".md");
    std::ofstream(encodedPath, std::ios::binary) << encoded;
    book.model->open(encodedPath, codec);
    check(std::get<Paragraph>(book.model->document->blocks[1]).sourceByteOffset == target,
          "Unicode BOM/CRLF/surrogate source offset");
    book.model->currentText = *book.model->sdk->verifiedAnchor(1, 0);
    book.model->open(encodedPath, codec, DelimitedView::TEXT);
    check(book.model->pendingSourceSeek == target, "Unicode source mode uses original byte coordinates");
  }
  const auto unsupportedPath = files.path / "unsupported.md";
  std::ofstream(unsupportedPath, std::ios::binary) << "# Title\n\n\x82\xa0\n";
  book.model->open(unsupportedPath, TextEncoding::SHIFT_JIS);
  for (const auto &block : book.model->document->blocks)
    if (const auto *paragraph = std::get_if<Paragraph>(&block))
      check(!paragraph->sourceByteOffset, "Unsupported multibyte codec must not expose false original coordinates");
  const auto retained = book.model->document;
  try {
    book.model->open(unsupportedPath, TextEncoding::SHIFT_JIS, DelimitedView::TEXT);
    check(false, "Unsupported source codec accepted");
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::UNSUPPORTED_FORMAT && book.model->document == retained && !book.model->textFile,
          "Failed source switch must preserve the reading document");
  }
}

void explicitTextEncoding(const std::filesystem::path &fixture) {
  StateDirectory files;
  StateDirectory state;
  const auto legacy = files.path / "legacy.txt";
  const auto unicode = files.path / "unicode.txt";

  std::ofstream(legacy, std::ios::binary) << "\x8f\xe0\xa8\xa2\xa5\xe2\n\nDOS text";
  std::ofstream(unicode, std::ios::binary) << "UTF8 ordinary text";
  ModelFixture book(fixture, state.path);
  const auto oldSource = book.model->document->source;

  try {
    book.model->open(legacy);
    check(false, "Strict AUTO accepted legacy bytes");
  } catch (const TextEncodingError &) {
    check(book.model->document->source == oldSource, "Encoding failure replaced the current book");
  }

  book.model->open(legacy, TextEncoding::CP866);
  book.model->unsaved = true;
  book.model->save();
  const auto base = PositionStore(state.path).directory();
  const auto profile = "text-v1-" + std::to_string(static_cast<unsigned>(TextEncoding::CP866)) + "-1";

  check(PositionStore(base / profile).load(legacy).has_value(), "Chosen encoding bookmark used another profile");
  book.model->open(unicode);
  book.model->unsaved = true;
  book.model->save();
  check(PositionStore(base / "text-v1-0-1").load(unicode).has_value(), "Encoding leaked into the next book");

  ModelFixture startup(legacy, {}, {}, {}, false);

  check(startup.model->textEncodingCandidate == legacy && startup.model->document->source.empty(),
        "A legacy startup file must preserve its native candidate and show a usable empty document");
}

namespace {
void csvControlLayout() {
  StateDirectory fixture;
  const auto file = fixture.path / "controls.csv";

  std::ofstream(file, std::ios::binary) << "Name,Comment,Formula\nAlice,\"Quoted, complete cell\",=literal\n";

  ModelFixture book(file);
  SceneFixture scene(book);

  scene.size = {112, 30};
  scene.settle();

  ThemePaintCapture paint;
  const auto capture = [&] {
    paint.runs.clear();

    const auto subtree = [&](const auto &self, Node<Widget> node) -> void {
      const auto info = ReadingModel::require(scene.app->tree().inspect(node), "CSV paint subtree");

      ReadingModel::require(scene.app->tree().paint(node, paint), "CSV controls paint");

      for (const auto child : info.children)
        self(self, child);
    };

    ReadingModel::require(scene.app->tree().frame([&] {
      // WidgetTree::paint invokes one hook; the test owns this bounded traversal.
      subtree(subtree, scene.chrome->pane.csv->body.node());
    }),
                          "CSV controls frame");
  };

  capture();
  check(!paint.contains("Retry") && !paint.contains("Cancel") && !paint.contains("Prev window") &&
          !paint.contains("Up/Down record") && !paint.contains("Columns"),
        "An idle table must hide recovery controls, redundant navigation and unnecessary column paging");
  check(scene.chrome->pane.csv->input(*scene.app, KeyEvent{.key = InputKey::DOWN}), "Select example record");
  check(scene.chrome->pane.csv->input(*scene.app, KeyEvent{.key = InputKey::RIGHT}), "Select example comment");
  scene.settle();
  ThemePaintCapture tablePaint;

  ReadingModel::require(scene.app->tree().frame([&] {
    ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.csv->view(), tablePaint),
                          "CSV full preview paint");
  }),
                        "CSV full preview frame");
  check(tablePaint.contains("Quoted, complete cell"), "A short cell was truncated despite sufficient column space");
  capture();
  if (!paint.contains("Cell R2 C2") || paint.contains("bytes ")) {
    std::cerr << "CSV detail state: row=" << book.model->csv->row << " column=" << book.model->csv->column << '\n';

    for (const auto &run : paint.runs)
      std::cerr << '[' << run.first << ']';

    std::cerr << '\n';
  }
  check(paint.contains("Cell R2 C2") && !paint.contains("bytes "),
        "Cell details must identify the selection without a permanent implementation byte range");

  scene.size = {48, 20};
  scene.settle();
  capture();
  check(paint.contains("Columns"), "Narrow tables must retain access to later columns");

  const auto wide = fixture.path / "columns.tsv";
  {
    std::ofstream output(wide);

    for (unsigned index = 1; index <= 73; ++index)
      output << (index == 1 ? "" : "\t") << "C" << index;
  }

  book.model->open(wide);
  scene.size = {112, 30};
  scene.settle();

  for (unsigned index = 1; index < 73; ++index)
    check(scene.chrome->pane.csv->input(*scene.app, KeyEvent{.key = InputKey::RIGHT}), "Later source column");

  scene.settle();
  capture();
  check(paint.contains("Column 73") && !paint.contains("Column 74") && paint.contains("71–73 / 73"),
        "The last column page must show only real columns, retaining the full source column identity");

  const auto empty = fixture.path / "empty.csv";

  std::ofstream(empty).close();
  book.model->open(empty);
  scene.settle();
  capture();
  check(book.model->csv->total == std::optional<std::uint64_t>{0} && !paint.contains("Retry") &&
          !paint.contains("Cancel"),
        "Completed empty tables must retire loading/recovery controls");
  check(scene.app->router().focused() == scene.chrome->pane.csv->view(),
        "Completed empty-table recovery must leave an eligible reading focus");
}

void csvLiteralView() {
  StateDirectory fixture;
  const auto file = fixture.path / "literal.csv";
  const std::string bytes = "ROW0,\"quoted\ncell\",=literal\r\nROW1,\"a,b\",42\r\n";

  std::ofstream(file, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));

  ModelFixture book(file, fixture.path / "positions");
  SceneFixture scene(book);

  scene.settle();
  check(book.model->isDelimited() && book.model->csv && !book.model->textFile,
        "A new CSV must still default to the parsed table");

  auto table = book.model->csv;
  const auto window = table->window;

  check(window && window->rows()[0].cells[1] == "quoted\ncell", "Literal-view fixture table was not parsed");
  check(scene.chrome->pane.csv->command(*scene.app, "ending"), "CSV last-record request");
  scene.settle();
  check(table->window->info().firstRecord == 1, "CSV last record did not leave the first table window");
  book.model->open(file, TextEncoding::UTF8, DelimitedView::TEXT);
  scene.settle();

  check(book.model->textFile.has_value(), "CSV literal source was not created");
  const auto raw = ReadingModel::require(documentViewStatus(scene.app->tree(), scene.chrome->pane.bounded.node()),
                                         "CSV literal frame status");
  ThemePaintCapture paint;

  ReadingModel::require(scene.app->tree().frame([&] {
    ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.bounded.node(), paint), "CSV literal frame paint");
  }),
                        "CSV literal frame");
  check(book.model->isDelimited() && !book.model->csv && book.model->textFile && book.model->document->blocks.empty() &&
          book.model->document->format == BookFormat::CSV && book.model->hasText,
        "Literal CSV must use the existing bounded text owner and retain CSV metadata");
  check(!raw.error && !raw.preparing && raw.byteExtent == bytes.size() && paint.contains("ROW0,\"quoted") &&
          paint.contains("cell\",=literal") && paint.contains("ROW1,\"a,b\",42"),
        "Literal CSV must display authored quotes, separators and physical lines");
  check(window->rows()[0].cells[1] == "quoted\ncell", "Switching view mutated an old pinned table window");

  book.model->open(file, TextEncoding::WINDOWS_1252);
  scene.settle();
  check(book.model->textFile && !book.model->csv &&
          book.model->textFile->requestedEncoding() == TextEncoding::WINDOWS_1252,
        "Encoding reopen must retain literal view and the requested codec");
  const auto savedByte = bytes.find("ROW1");

  check(boundedSeek(*book.model, scene.chrome->pane.bounded, savedByte), "CSV literal byte seek");
  scene.settle();
  check(book.model->currentSourceByte == savedByte, "CSV literal seek was not synchronized");
  book.model->open(file, TextEncoding::WINDOWS_1252, DelimitedView::TABLE);
  scene.settle();
  check(book.model->csv && !book.model->textFile && book.model->csv->encoding == TextEncoding::WINDOWS_1252 &&
          book.model->csv->window && book.model->csv->window->info().firstRecord == 0 &&
          book.model->csv->window->rows()[1].cells[1] == "a,b",
        "Switching back must release literal presentation and parse with the selected codec");
  check(book.model->csv != table && book.model->csv->epoch > table->epoch,
        "A view switch must use a fresh table identity, never an old source generation");
  book.model->open(file, TextEncoding::WINDOWS_1252, DelimitedView::TEXT);
  scene.settle();
  check(book.model->currentSourceByte == savedByte && book.model->bookmark().sourceByteOffset == savedByte,
        "Table/text roundtrip must restore the separately saved literal byte position");

  // Reject table grammar independently of the ordinary source viewer.
  const auto malformed = fixture.path / "malformed.tsv";

  std::ofstream(malformed, std::ios::binary) << "RAW\t\"unterminated\n";
  book.model->open(malformed, TextEncoding::UTF8, DelimitedView::TEXT);
  scene.settle();
  paint.runs.clear();
  ReadingModel::require(scene.app->tree().frame([&] {
    ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.bounded.node(), paint),
                          "Malformed TSV literal paint");
  }),
                        "Malformed TSV literal frame");
  check(book.model->document->format == BookFormat::TSV && paint.contains("unterminated"),
        "Literal TSV must remain readable when its table quote grammar is invalid");

  const auto plain = fixture.path / "ordinary.txt";

  std::ofstream(plain) << "Ordinary text";
  book.model->open(plain);
  scene.settle();
  check(!book.model->isDelimited() && !book.model->csv && !book.model->textFile,
        "Delimited view selection must not alter ordinary text loading");
  book.model->open(file);
  scene.settle();
  check(book.model->csv && book.model->delimitedView == DelimitedView::TABLE,
        "An explicit new open must return to the default table mode");
}

void csvWindowsAndColumns() {
  const auto chooser = bookFileDialogOptions({}, {});
  check(validFileDialogOptions(chooser) && chooser.suffixes.empty(),
        "Table viewing must retain the programme's valid all-files chooser policy");

  StateDirectory directory;
  const auto file = directory.path / "windows.csv";
  {
    std::ofstream output(file, std::ios::binary);
    for (unsigned index = 0; index < 70; ++index)
      output << "ROW" << index << ",\"quoted\ncell\",=literal\r\n";
  }

  ModelFixture book(file);
  check(book.model->csv && book.model->document->blocks.empty(), "CSV must bypass whole-document materialization");
  SceneFixture scene(book);
  ReadingModel::require(scene.chrome->pane.focus(), "CSV initial reading focus");
  std::cout << "CSV bootstrap prepare\n";
  scene.pump();
  std::cout << "CSV bootstrap worker\n";
  scene.executor.runOne();
  ReadingModel::require(scene.app->scheduler().dispatch(), "CSV delivery before bootstrap receipt");
  const auto bootstrapGeneration = book.model->csv->generation;
  check(scene.chrome->pane.csv->command(*scene.app, "beginning"), "CSV early Home");
  check(book.model->csv->generation == bootstrapGeneration,
        "Early Home superseded an in-flight bootstrap model transaction");
  scene.settle();
  auto state = book.model->csv;
  check(scene.app->router().focused() == scene.chrome->pane.csv->view(),
        "Bootstrap transferred the reading focus to an unrelated control");
  check(state->window && state->window->rows().size() == 64 && state->window->info().firstRecord == 0,
        "CSV initial finite window was not admitted");
  check(scene.chrome->pane.csv->status().find("unknown total") != std::string::npos,
        "First CSV window invented a total row count");
  ReadingModel::require(scene.chrome->pane.focus(), "CSV focus");

  const auto paint = [&] {
    ThemePaintCapture capture;
    ReadingModel::require(scene.app->tree().frame([&] {
      ReadingModel::require(scene.app->tree().paint(scene.chrome->pane.csv->view(), capture), "CSV paint");
    }),
                          "CSV paint frame");
    return capture;
  };

  check(paint().contains("ROW0"), "CSV table did not paint the first admitted source record");
  // Fill DATA after delivery, before the model publisher is serviced: acceptance must be retriable and cancellable.
  check(scene.chrome->pane.csv->command(*scene.app, "next-page"), "CSV pressure target");
  scene.pump();
  scene.executor.runOne();
  ReadingModel::require(scene.app->scheduler().dispatch(), "CSV delivery before queue pressure");
  auto pressureScope = ReadingModel::require(scene.app->scheduler().makeScope(), "CSV pressure scope");
  auto pressure = ReadingModel::require(scene.app->scheduler().connect<int>(
                                          pressureScope,
                                          [](std::shared_ptr<const int>) {
                                          },
                                          SchedulerLane::DATA, SchedulerOverflow::REJECT),
                                        "CSV pressure channel");
  const auto value = std::make_shared<const int>(1);
  bool filled = false;

  for (unsigned index = 0; index < 4096; ++index) {
    auto sent = pressure.publisher.publish(value);
    if (!sent) {
      check(sent.error() == SchedulerError::WOULD_BLOCK, "Unexpected CSV pressure publication error");
      filled = true;
      break;
    }
  }

  check(filled, "CSV pressure fixture did not fill the bounded scheduler queue");
  ReadingModel::require(scene.scene->afterDispatch(*scene.app), "CSV publication backpressure");
  scene.chrome->pane.csv->cancel();
  scene.settle();
  check(state->window->info().firstRecord == 0, "Cancel applied a previously unaccepted model replacement");
  ReadingModel::require(pressureScope.close(), "CSV pressure close");

  // Rebind an already loaded source while publication is refused, then cancel.
  auto switchScope = ReadingModel::require(scene.app->scheduler().makeScope(), "CSV switch pressure scope");
  auto switchPressure = ReadingModel::require(scene.app->scheduler().connect<int>(
                                                switchScope,
                                                [](std::shared_ptr<const int>) {
                                                },
                                                SchedulerLane::DATA, SchedulerOverflow::REJECT),
                                              "CSV switch pressure channel");
  bool switchFilled = false;
  for (unsigned index = 0; index < 4096; ++index) {
    if (!switchPressure.publisher.publish(value)) {
      switchFilled = true;
      break;
    }
  }
  check(switchFilled, "CSV switch fixture did not fill scheduler queue");
  check(scene.chrome->pane.csv->setSource({}), "CSV switch must detach the previous binding");
  check(scene.chrome->pane.csv->setSource(state), "CSV switch must rebind the loaded source");
  ReadingModel::require(scene.scene->afterDispatch(*scene.app), "CSV switch under scheduler pressure");
  scene.chrome->pane.csv->cancel();
  ReadingModel::require(switchScope.close(), "CSV switch pressure close");
  scene.settle();
  ReadingModel::require(scene.chrome->pane.csv->focus(), "CSV cancelled switch focus");
  check(scene.app->router().focused() != scene.chrome->pane.csv->view(),
        "Cancelled unaccepted source switch must not reveal the table");
  check(scene.chrome->pane.csv->status().find("Retry") != std::string::npos,
        "Cancelled source switch must explain how to retry");
  ReadingModel::require(scene.app->router().dispatch(KeyEvent{.key = InputKey::ENTER}), "CSV retry button");
  scene.pump();
  scene.executor.runOne();
  scene.settle();
  ReadingModel::require(scene.chrome->pane.csv->focus(), "CSV retried switch focus");
  check(scene.app->router().focused() == scene.chrome->pane.csv->view(),
        "Retry must reveal the table after cancelled source switch");

  ReadingModel::require(scene.scene->input(*scene.app, KeyEvent{.key = InputKey::PAGE_DOWN}), "CSV next shortcut");
  scene.pump();
  scene.executor.runOne();
  scene.afterDispatch();
  check(state->window->info().firstRecord == 0, "Delivery acceptance was mistaken for applied model replacement");
  scene.settle();
  check(state->window->info().firstRecord == 64 && state->window->rows().size() == 6 && state->total == 70,
        "CSV NEXT lost the partial final window or exact EOF count");
  check(paint().contains("ROW64") && !paint().contains("ROW0"), "Table frame and accepted global window disagree");
  check(scene.chrome->pane.csv->command(*scene.app, "ending"), "CSV proven End command");
  scene.settle();
  check(state->window->info().firstRecord == 69 && state->window->rows()[0].cells[0] == "ROW69",
        "Known EOF must allow access to the actual last record without claiming an unknown total");
  check(scene.chrome->pane.csv->command(*scene.app, "previous-page"), "CSV Prev from proven End");
  scene.settle();
  check(state->window->info().firstRecord == 64, "Prev from proven End lost its actual earlier window");
  check(scene.chrome->pane.csv->command(*scene.app, "previous-page"), "CSV Prev command");
  scene.settle();
  check(state->window->info().firstRecord == 0, "CSV Prev did not restore its actual earlier record range");

  CellPoint point;
  ReadingModel::require(scene.app->tree().frame([&] {
    auto layout = ReadingModel::require(
      LayoutSnapshot::capture(scene.app->tree(), scene.app->root(), LayoutSnapshotProfile::GEOMETRY), "CSV snapshot");
    const auto geometry = ReadingModel::require(layout.geometry(scene.chrome->pane.csv->view()), "CSV geometry");
    point = geometry.geometry.surface.origin();
  }),
                        "CSV geometry frame");
  MouseInputEvent click;
  click.action = MouseAction::PRESS;
  click.button = MouseButton::LEFT;
  click.column = point.x + 2;
  click.row = point.y + 2;
  const auto clicked = ReadingModel::require(scene.scene->input(*scene.app, click), "CSV mouse select");

  if (!clicked)
    ReadingModel::require(scene.app->router().dispatch(click), "CSV mouse routing");
  scene.settle();
  check(state->row == 1, "CSV mouse selection did not update the full-cell details record");
  MouseInputEvent wheel;
  wheel.action = MouseAction::SCROLL;
  wheel.button = MouseButton::WHEEL_DOWN;
  wheel.wheelDelta = 1;
  wheel.column = click.column;
  wheel.row = click.row;
  ReadingModel::require(scene.scene->input(*scene.app, wheel), "CSV wheel");
  scene.settle();
  check(state->row == 2, "CSV wheel was sent to the hidden text viewer");

  const auto wide = directory.path / "columns.tsv";
  const std::string complete = "FULL-" + std::string(5000, 'x') + "-TAIL";
  {
    std::ofstream output(wide, std::ios::binary);
    for (unsigned column = 0; column < 70; ++column) {
      if (column)
        output << '\t';
      output << (column == 69 ? complete : "C" + std::to_string(column + 1));
    }
  }

  auto old = state->window;
  book.model->open(wide);
  scene.pump();
  check(!paint().contains("ROW0"), "Opening another source painted a stale previous namespace");
  scene.settle();
  state = book.model->csv;
  check(state->window && state->window->rows()[0].cells.size() == 70, "TSV columns after 64 were discarded");

  for (unsigned column = 0; column < 69; ++column)
    check(scene.chrome->pane.csv->input(*scene.app, KeyEvent{.key = InputKey::RIGHT}), "CSV next column");

  scene.settle();
  check(state->column == 69 && paint().contains("FULL-"), "Later column page is not reachable in the real table");
  check(state->window->rows()[0].cells[69] == complete, "Bounded table preview destroyed the complete stored cell");

  for (unsigned part = 0; part < 1500; ++part)
    check(scene.chrome->pane.csv->input(*scene.app, KeyEvent{.key = InputKey::CHARACTER, .scalar = U']'}),
          "CSV next cell part");

  check(state->cellOffset > 4900 && state->cellOffset < complete.size(),
        "Full-cell detail parts cannot reach the original tail");
  check(old->rows()[0].cells[0] == "ROW0", "Source replacement invalidated an independently held immutable window");

  for (const auto theme : {ThemeMode::LIGHT, ThemeMode::DARK}) {
    book.model->palette = resolveReaderTheme(theme);
    ReadingModel::require(scene.managed->theme(readerStyleSheet(book.model->palette)), "CSV theme");
    scene.size = {48, 20};
    scene.settle();
    check(state->window->rows()[0].cells[69] == complete, "Narrow/theme reprepare lost complete cell data");
  }

  const auto previews = directory.path / "preview-budget.csv";
  const std::string controls(64, '\n');
  {
    std::ofstream output(previews, std::ios::binary);
    for (unsigned row = 0; row < 70; ++row) {
      for (unsigned column = 0; column < 8; ++column) {
        if (column)
          output << ',';
        output << '"' << controls << '"';
      }
      output << "\r\n";
    }
  }

  book.model->open(previews);
  scene.size = {512, 90};
  scene.settle();
  state = book.model->csv;
  auto full = state->window;
  check(full && full->rows().size() == 64 && paint().contains("\\n\\n"),
        "Maximum visible escaped previews did not prepare a complete finite frame");
  RowRange visible;
  ReadingModel::require(scene.app->tree().read(scene.chrome->pane.csv->view(),
                                               [&](const auto &table) {
                                                 visible = table.visibleRange();
                                               }),
                        "CSV full preview range");
  check(visible.count == 64 && paint().contains("Column 8"),
        "Escaped preview boundary did not expose64rows and8columns");
  for (const auto theme : {ThemeMode::DARK, ThemeMode::LIGHT}) {
    book.model->palette = resolveReaderTheme(theme);
    ReadingModel::require(scene.managed->theme(readerStyleSheet(book.model->palette)), "CSV preview frame theme");
    scene.settle();
    check(paint().contains("\\n\\n") && full->rows()[0].cells[0] == controls,
          "Transactional escaped preview reprepare lost original data");
  }

  check(scene.chrome->pane.csv->command(*scene.app, "next-page"), "CSV preview overlap window");
  scene.settle();
  check(state->window->info().firstRecord == 64 && full->rows()[0].cells[0] == controls,
        "Escaped preview frames did not retain old/new window pins independently");
}
} // namespace

int main(int argc, char **argv) {
  try {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
      std::cout
        << "Usage: reader_portals_host_tests DEMO_FB2 | --raster-profile | --markdown-progress FILE | "
           "--reading-navigation | --link-addresses | --bookmarks | --help\n"
           "DEMO_FB2 runs host contracts with an original local fixture.\n"
           "--raster-profile runs only palette, work and writer contracts without files or windows.\n"
           "--markdown-progress FILE checks page progress through a local Markdown fixture without windows.\n"
           "--reading-navigation runs existing page geometry, spread and theme navigation checks.\n"
           "--link-addresses checks the readonly address inspector with an owned Markdown fixture.\n"
           "--bookmarks checks named logical marks and lookup/restore failures with owned fixtures, without windows.\n"
           "Exit 0: pass/help; 1: assertion, invalid arguments or setup failure.\n";
      return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--raster-profile") {
      nativeRasterUpdates();
      nativeRasterPaletteWorkBudget();
      std::cout << "Reader raster profile checks passed.\n";
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "--markdown-progress") {
      markdownScrollProgress(argv[2]);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "--reading-navigation") {
      pendingThemeFrame();
      hiddenContentsNavigation();
      pendingTextPageGeometry();
      twoColumnTextNavigation();
      std::cout << "Reader reading navigation checks passed.\n";
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "--link-addresses") {
      documentLinkAddresses();
      std::cout << "Reader link address checks passed.\n";
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "--bookmarks") {
      namedBookmarks();
      return 0;
    }

    check(argc == 2, "Expected the original demo FB2 fixture path");
    csvControlLayout();
    csvLiteralView();
    std::cout << "CSV windows and columns\n";
    csvWindowsAndColumns();
    themePreferences(argv[1]);
    pendingThemeFrame();
    requestedTextColumns();
    pageLayoutPreferences(argv[1]);
    fixedSpreadNavigation(argv[1]);
    fixedSpreadResize(argv[1]);
    fixedSpreadZeroRangeAnchor(argv[1]);
    hiddenContentsNavigation();
    pendingTextPageGeometry();
    twoColumnTextNavigation();
    sourceChooserOptions();
    boundedTextNavigation();
    boundedSqlSyntax();
    managedRunnerFailures();
    nativeRasterUpdates();
    nativeRasterPaletteWorkBudget();
    cardAdmissionFallback(argv[1]);
    catalogueSaveCompletionIdentity(argv[1]);
    chooserBatchIntents(argv[1]);
    documentInfoEscape(argv[1]);
    documentLinkAddresses();
    namedBookmarks();
    optionalGraphicFontControls(argv[1]);
    settingsArrowFocus(argv[1]);
    widthModeKeyboard(argv[1]);
    markdownSwitchConsumerPressure(argv[1]);
    independentDocumentWidths(argv[1]);
    markdownRepresentations(argv[1]);
    documentViewOptions(argv[1]);
    explicitTextEncoding(argv[1]);
    std::cout << "Cold navigation\n";
    navigation(argv[1]);
    invalidSavedByteDoesNotBlockOpening();
    std::cout << "Scene page intents\n";
    scenePageIntents(argv[1]);
    pendingPdfPage(argv[1]);
    std::cout << "Fit returns to top\n";
    fitReturnsToTop(argv[1]);
    std::cout << "Scoped character shortcuts\n";
    textShortcutsStayInReadingViewport(argv[1]);
    keymapFocusAndSequences(argv[1]);
    keymapReloadAndRecovery(argv[1]);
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
