// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "csv_table.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <reader/text.hpp>
#include <type_traits>

namespace reader {
namespace {
using namespace portals;
// Cover two transactional prepared frames, owning Grapheme vectors (not only UTF-8),
// headers, schemas and formatter temporaries on the supported MSVC/libstdc++ builds.
constexpr std::size_t PRESENTATION_BYTES = 8 * 1024 * 1024;
constexpr std::size_t DELIVERY_BYTES = 8192;
constexpr std::size_t PREVIEW_BYTES = 24;
constexpr std::size_t MAX_COLUMN_PAGE = 8;
constexpr std::size_t MAX_PREPARED_GRAPHEMES = 2 * PREVIEW_BYTES + 3;
// Two frames, twofold supported vector growth, and a per-cell ownership envelope.
constexpr std::size_t PREPARED_ENVELOPE =
  2 * 64 * (MAX_COLUMN_PAGE + 1) * (2 * MAX_PREPARED_GRAPHEMES * sizeof(Grapheme) + 1024);
static_assert(PRESENTATION_BYTES >= PREPARED_ENVELOPE);

constexpr std::size_t MAX_HISTORY = 128;

constexpr int RECORD_COLUMN_WIDTH = 10;
constexpr int CELL_COLUMN_WIDTH = 18;

template <class E> std::string tableFailure(const E &error) {
  if constexpr (std::is_enum_v<E>)
    return "Could not update the table view (error " + std::to_string(static_cast<int>(error)) + ")";
  else if constexpr (std::same_as<E, TextError>)
    return "Could not format the table text (error " + std::to_string(static_cast<int>(error.kind)) + ")";
  else
    return "Could not update the table view (managed phase " + std::to_string(static_cast<int>(error.phase)) + ")";
}

template <class T, class E> T checked(std::expected<T, E> value) {
  if (!value)
    throw ReaderError(ErrorCode::IO_ERROR, tableFailure(value.error()));

  return std::move(*value);
}

template <class E> void checked(std::expected<void, E> value) {
  if (!value)
    throw ReaderError(ErrorCode::IO_ERROR, tableFailure(value.error()));
}

class EmptySnapshot final : public ModelSnapshot<CsvTableRow> {
public:
  explicit EmptySnapshot(std::uint64_t revision) : ModelSnapshot(revision, 0) {
  }

  ModelRows<CsvTableRow> read(RowRange range) const override {
    return range.first == 0 && range.count == 0 ? ModelRows<CsvTableRow>{RangeState::READY, {}, {}}
                                                : ModelRows<CsvTableRow>{RangeState::FAILED, {}, "Empty table"};
  }
};

std::size_t scalarPrefix(std::string_view text, std::size_t bytes) {
  auto end = std::min(text.size(), bytes);

  while (end && end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80)
    --end;

  return end;
}

GraphemeText displayText(std::string text, WidthPolicy policy) {
  return checked(GraphemeText::from(text, policy));
}

void setLabel(Application &app, const ui::Ref<Label> &label, std::string text) {
  // Fluent mutations reject active managed preparation; low-level presentation is allowed.
  checked(setControlText(app.tree(), label.node(), displayText(std::move(text), app.widthPolicy())));
}
} // namespace

struct CsvTableController::Delivery {
  SourceCredit credit;
  std::uint64_t epoch{};
  CsvWindowRequest request;
  std::expected<CsvReadProgress, CsvReadFailure> result;
};

class CsvTableController::Job final : public BackgroundJob {
public:
  Job(std::shared_ptr<CsvFileReader> reader, Publisher<Delivery> publisher, std::shared_ptr<Delivery> delivery)
      : reader_(std::move(reader)), publisher_(std::move(publisher)), delivery_(std::move(delivery)) {
  }

  void run(std::stop_token stop) noexcept override {
    try {
      delivery_->result = reader_->advance(delivery_->request, stop);
    } catch (...) {
      // The preallocated fallback remains owning and bounded even on allocation failure.
      delivery_->result = std::unexpected(CsvReadFailure{ErrorCode::IO_ERROR, {}, {}, {}});
    }
  }

  std::expected<void, AsyncError> publish() override {
    if (stopToken().stop_requested())
      return std::unexpected(AsyncError::CANCELLED);

    const auto sent = publisher_.publish(std::shared_ptr<const Delivery>(delivery_));

    if (sent)
      return {};

    switch (sent.error()) {
    case SchedulerError::WOULD_BLOCK:
      return std::unexpected(AsyncError::WOULD_BLOCK);
    case SchedulerError::NO_MEMORY:
      return std::unexpected(AsyncError::NO_MEMORY);
    case SchedulerError::CLOSED:
      return std::unexpected(AsyncError::CLOSED);
    default:
      return std::unexpected(AsyncError::CALLBACK_FAILED);
    }
  }

private:
  std::shared_ptr<CsvFileReader> reader_;

  Publisher<Delivery> publisher_;

  std::shared_ptr<Delivery> delivery_;
};

std::optional<DelimitedTextDelimiter> delimitedFileDelimiter(const std::filesystem::path &path) {
  auto extension = path.extension().u8string();

  std::ranges::transform(extension, extension.begin(), [](char8_t value) {
    return value >= u8'A' && value <= u8'Z' ? static_cast<char8_t>(value + (u8'a' - u8'A')) : value;
  });

  if (extension == u8".csv")
    return DelimitedTextDelimiter::COMMA;

  if (extension == u8".tsv")
    return DelimitedTextDelimiter::TAB;

  return {};
}

CsvTableController::CsvTableController(std::shared_ptr<SourceBudget> budget, BackgroundExecutor &executor)
    : budget_(std::move(budget)), latest_(executor) {
  credit_ = checked(budget_->reserve({.bytes = PRESENTATION_BYTES}));
  model_ = ui::model<CsvTableRow>(std::make_shared<EmptySnapshot>(modelRevision_));
}

CsvTableController::~CsvTableController() {
  latest_.cancel();
  (void)scope_.close();
}

ui::Description<Column> CsvTableController::describe() {
  const auto weak = weak_from_this();
  const std::array<TableColumn<CsvTableRow>, 1> initial{
    {{{1, 1}, displayText("Record", {}), RECORD_COLUMN_WIDTH, [](const CsvTableRow &row) {
        return displayText(std::to_string(row.record->ordinal + 1), {});
      }}}};

  ui::VirtualTableConfig<CsvTableRow> configuration;

  configuration.prepared = [weak](const ModelFrame<CsvTableRow> &frame,
                                  const std::optional<ModelRequest<CsvTableRow>> &) {
    if (auto self = weak.lock()) {
      try {
        self->prepared(frame);
      } catch (const ReaderError &error) {
        if (self->state_)
          self->state_->error = error.what();
        throw;
      }
    }

    return std::expected<void, TreeError>{};
  };

  // Controls stay outside the finite model: file navigation never invents model rows.
  return ui::vbox(body,
                  ui::hbox(recoveryRow_,
                           ui::button(retryButton_, "Retry",
                                      [weak] {
                                        if (auto self = weak.lock(); self && self->state_)
                                          self->request(self->state_->target);
                                      }),
                           ui::spacing(1),
                           ui::button(cancelButton_, "Cancel",
                                      [weak] {
                                        if (auto self = weak.lock())
                                          self->cancel();
                                      })),
                  ui::hbox(columnsRow_, ui::label("Columns"), ui::spacing(1),
                           ui::button(previousColumns_, "<",
                                      [weak] {
                                        if (auto self = weak.lock())
                                          self->shiftColumn(false);
                                      }),
                           ui::spacing(1), ui::label(columnsText_, ""), ui::spacing(1),
                           ui::button(nextColumns_, ">",
                                      [weak] {
                                        if (auto self = weak.lock())
                                          self->shiftColumn(true);
                                      }))
                    .visible(false),
                  ui::virtualTable(table_, model_, initial, std::move(configuration)).flexX(1).flexY(1),
                  ui::vbox(ui::hbox(ui::label(cellHeading_, "Select a cell").flexX(1), ui::spacing(1),
                                    ui::button(previousPart_, "<",
                                               [weak] {
                                                 if (auto self = weak.lock())
                                                   self->shiftCellPart(false);
                                               })
                                      .visible(false),
                                    ui::spacing(1),
                                    ui::button(nextPart_, ">",
                                               [weak] {
                                                 if (auto self = weak.lock())
                                                   self->shiftCellPart(true);
                                               })
                                      .visible(false)),
                           ui::label(cellText_, "").height(1).flexX(1))
                    .framed(FrameOptions{.sides = {.top = true, .right = false, .bottom = false, .left = false}})
                    .flexX(1))
    .flexX(1)
    .flexY(1);
}

void CsvTableController::attach(Application &app) {
  app_ = &app;
  scope_ = checked(app.scheduler().makeScope());

  const auto weak = weak_from_this();
  auto connection = checked(app.scheduler().connect<Delivery>(
    scope_,
    [weak](std::shared_ptr<const Delivery> delivery) {
      if (auto self = weak.lock())
        self->accept(std::move(delivery));
    },
    SchedulerLane::DATA, SchedulerOverflow::REPLACE_LATEST));

  subscription_ = std::move(connection.subscription);
  publisher_ = std::move(connection.publisher);
}

bool CsvTableController::setSource(std::shared_ptr<CsvTableState> state) {
  if (state_ == state)
    return false;

  latest_.cancel();
  state_ = std::move(state);
  snapshot_.reset();
  candidate_ = state_ ? state_->window : nullptr;
  pendingModel_.reset();
  published_ = false;
  sourceSwitch_ = true;
  revealPending_ = false;
  pending_ = retry_ = false;
  publish_ = columnsChanged_ = true;

  if (state_) {
    const auto bookmark = state_->bookmarkTarget;

    request(bookmark ? bookmark->record : state_->window ? state_->window->info().firstRecord : 0);
    state_->bookmarkTarget = bookmark;
  }

  candidate_ = state_ ? state_->window : nullptr;
  publish_ = true;

  return true;
}

void CsvTableController::request(std::uint64_t target) {
  if (pendingModel_)
    return; // Keep one model transaction until its prepared receipt, including backpressure.

  if (!state_ || state_->generation == std::numeric_limits<std::uint64_t>::max())
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV navigation identity exhausted");

  state_->bookmarkTarget.reset();
  candidate_.reset();
  publish_ = sourceSwitch_;

  latest_.cancel();
  ++state_->generation;
  state_->target = target;
  state_->error.clear();
  pending_ = retry_ = true;
}

void CsvTableController::cancel() {
  if (!state_ || (pendingModel_ && published_))
    return;

  latest_.cancel();
  state_->bookmarkTarget.reset();
  pending_ = retry_ = publish_ = false;
  candidate_.reset();

  pendingModel_.reset();

  state_->error = sourceSwitch_ ? "Loading cancelled; choose Retry to open this table."
                                : "Loading cancelled; the accepted window remains readable.";
}

void CsvTableController::submit() {
  auto credit = budget_->reserve({.bytes = DELIVERY_BYTES});

  if (!credit) {
    state_->error = "Table memory is held by pinned windows; retry after releasing them.";
    pending_ = retry_ = false;

    return;
  }

  auto delivery = std::make_shared<Delivery>();

  delivery->credit = std::move(*credit);
  delivery->epoch = state_->epoch;
  delivery->request = {state_->target, state_->generation};
  checked(latest_.replace(std::make_unique<Job>(state_->reader, publisher_, std::move(delivery))));
  retry_ = false;
}

void CsvTableController::accept(std::shared_ptr<const Delivery> delivery) {
  if (!pending_ || !state_ || delivery->epoch != state_->epoch || delivery->request.generation != state_->generation ||
      delivery->request.firstRecord != state_->target)
    return;

  if (!delivery->result) {
    state_->error =
      delivery->result.error().message.empty() ? "Table worker failed." : delivery->result.error().message;
    pending_ = false;
    state_->bookmarkTarget.reset();

    return;
  }

  const auto &result = *delivery->result;

  if (result.sourceEpoch != state_->epoch || result.navigationGeneration != state_->generation)
    return;

  state_->scannedByteOffset = result.scannedByteOffset;

  if (result.state == CsvReadState::PENDING) {
    retry_ = true;

    return;
  }

  state_->total = result.totalRecords;

  if (result.state == CsvReadState::END) {
    pending_ = retry_ = false;
    if (state_->bookmarkTarget) {
      state_->bookmarkTarget.reset();
      state_->error = "Bookmark record is outside the table; bookmark preserved.";
    }

    return;
  }

  if (!result.window || result.window->info().revision != result.revision ||
      result.window->info().sourceEpoch != state_->epoch ||
      result.window->info().navigationGeneration != state_->generation)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Table worker returned mismatched window metadata");

  candidate_ = result.window;
  publish_ = true;
}

void CsvTableController::commit(std::shared_ptr<const CsvWindow> window) {
  if (state_->window == window)
    return;

  if (state_->window && window->info().firstRecord > state_->window->info().firstRecord) {
    if (state_->previous.size() == MAX_HISTORY)
      state_->previous.erase(state_->previous.begin());

    state_->previous.push_back(state_->window->info().firstRecord);
  } else {
    while (!state_->previous.empty() && state_->previous.back() >= window->info().firstRecord)
      state_->previous.pop_back();
  }

  const bool sameStart = state_->window && state_->window->info().firstRecord == window->info().firstRecord;

  state_->window = std::move(window);

  if (!sameStart) {
    state_->row = state_->cellOffset = 0;
  } else {
    state_->row = std::min(state_->row, state_->window->rows().empty() ? 0 : state_->window->rows().size() - 1);
  }

  std::size_t columns = 0;

  for (const auto &row : state_->window->rows())
    columns = std::max(columns, row.cells.size());

  state_->column = std::min(state_->column, columns ? columns - 1 : 0);
  if (state_->bookmarkTarget && state_->window->info().firstRecord == state_->bookmarkTarget->record) {
    const auto target = *state_->bookmarkTarget;

    state_->bookmarkTarget.reset();
    if (!state_->window->rows().empty() && state_->window->rows().front().ordinal == target.record &&
        target.column < state_->window->rows().front().cells.size()) {
      state_->row = 0;
      state_->column = static_cast<std::size_t>(target.column);
    } else {
      state_->error = "Bookmark record or column is unavailable; the bookmark was preserved.";
    }
  }
  selectionDirty_ = columnsChanged_ = true;
}

void CsvTableController::prepared(const ModelFrame<CsvTableRow> &frame) {
  if (revealPending_) {
    checked(app_->tree().setVisible(table_.node(), true));
    revealPending_ = false;
  }

  if (pendingModel_ && published_ && frame.dataRevision() == pendingModel_->revision()) {
    auto snapshot = std::dynamic_pointer_cast<const CsvWindowModel>(frame.snapshot());

    if (snapshot && (!state_ || snapshot->window()->info().sourceEpoch != state_->epoch ||
                     (snapshot->window() != state_->window &&
                      snapshot->window()->info().navigationGeneration != state_->generation))) {
      // Never promote rejected model data into the displayed domain owner.
      snapshot_.reset();
      pendingModel_.reset();
      candidate_ = state_ ? state_->window : nullptr;
      published_ = false;
      publish_ = sourceSwitch_ = true;
      hideTable(*app_);

      return;
    }

    if (state_ && snapshot && snapshot->window()->info().sourceEpoch == state_->epoch &&
        (snapshot->window() == state_->window ||
         snapshot->window()->info().navigationGeneration == state_->generation)) {
      commit(snapshot->window());

      if (state_->column / columnCount_ * columnCount_ != columnFirst_) {
        // A shorter schema becomes visible only after a new preparation of its columns.
        refreshColumns(*app_, width_, palette_);
        hideTable(*app_);
        revealPending_ = true;
      }

      if (snapshot->window()->info().navigationGeneration == state_->generation)
        pending_ = false;
    }

    snapshot_ = std::move(snapshot);
    pendingModel_.reset();
    published_ = false;

    if (sourceSwitch_) {
      checked(app_->tree().setVisible(table_.node(), true));
      sourceSwitch_ = false;
    }
  }

  if (!state_ || !snapshot_ || snapshot_->revision() != frame.dataRevision())
    return;

  if (selectionDirty_ && state_->row < state_->window->rows().size()) {
    const auto id = RowId{state_->window->rows()[state_->row].ordinal + 1, state_->epoch};

    checked(setVirtualTableSelection(app_->tree(), table_.node(), id));
    selectionDirty_ = false;
  }

  std::optional<RowId> selected;

  checked(app_->tree().read(table_.node(), [&](const auto &table) {
    selected = table.selection();
  }));

  if (!selectionDirty_ && selected) {
    const auto found = snapshot_->locateRow(*selected);

    if (found.state == RowLookupState::FOUND && found.index != state_->row) {
      state_->row = static_cast<std::size_t>(found.index);
      state_->cellOffset = 0;
    }
  }

  refreshDetails();

  if (statusLabel.node() != Node<Label>{})
    setLabel(*app_, statusLabel, status());
}

void CsvTableController::next() {
  if (!state_ || !state_->window || pending_ || state_->window->info().finalEnd)
    return;

  const auto &window = *state_->window;

  if (window.rows().empty() ||
      window.rows().size() > std::numeric_limits<std::uint64_t>::max() - window.info().firstRecord)
    return;

  if (state_->total && window.info().firstRecord + window.rows().size() >= *state_->total)
    return;

  request(window.info().firstRecord + window.rows().size());
}

void CsvTableController::previous() {
  if (!state_ || !state_->window || pending_ || state_->window->info().firstRecord == 0)
    return;

  const auto current = state_->window->info().firstRecord;
  const auto target = state_->previous.empty() ? (current > 64 ? current - 64 : 0) : state_->previous.back();

  request(target);
}

void CsvTableController::shiftColumn(bool forward) {
  if (!state_ || !state_->window)
    return;

  std::size_t columns = 0;

  for (const auto &row : state_->window->rows())
    columns = std::max(columns, row.cells.size());

  if (forward)
    state_->column = std::min(columns ? columns - 1 : 0, state_->column + columnCount_);
  else
    state_->column = state_->column > columnCount_ ? state_->column - columnCount_ : 0;

  state_->cellOffset = 0;
  columnsChanged_ = true;
}

std::string_view CsvTableController::selectedCell() const {
  if (!state_ || !state_->window || state_->row >= state_->window->rows().size())
    return {};

  const auto &cells = state_->window->rows()[state_->row].cells;

  return state_->column < cells.size() ? std::string_view(cells[state_->column]) : std::string_view{};
}

void CsvTableController::shiftCellPart(bool forward) {
  if (!state_)
    return;

  const auto cell = selectedCell();

  if (forward) {
    const auto count = scalarPrefix(cell.substr(state_->cellOffset), cellPartBytes_);

    if (count < cell.size() - state_->cellOffset)
      state_->cellOffset += count;
  } else {
    auto offset = state_->cellOffset > cellPartBytes_ ? state_->cellOffset - cellPartBytes_ : 0;

    while (offset && (static_cast<unsigned char>(cell[offset]) & 0xc0) == 0x80)
      --offset;

    state_->cellOffset = offset;
  }
}

void CsvTableController::refreshColumns(Application &app, int width, const ThemePalette &palette) {
  const auto widthCount = static_cast<std::size_t>(
    std::clamp((width - RECORD_COLUMN_WIDTH) / CELL_COLUMN_WIDTH, 1, static_cast<int>(MAX_COLUMN_PAGE)));
  std::size_t columnsInWindow = 1;

  if (state_ && state_->window)
    for (const auto &row : state_->window->rows())
      columnsInWindow = std::max(columnsInWindow, row.cells.size());

  const auto count = std::min(widthCount, columnsInWindow);

  cellPartBytes_ = static_cast<std::size_t>(std::clamp((width - 4) / 2, 4, 256));

  if (count != columnCount_) {
    columnCount_ = count;
    columnsChanged_ = true;
  }

  const auto first = state_ ? state_->column / columnCount_ * columnCount_ : 0;

  if (first != columnFirst_)
    columnsChanged_ = true;

  if (!columnsChanged_ && palette_ == palette && width_ == width)
    return;

  columnFirst_ = first;
  palette_ = palette;
  width_ = width;

  const auto policy = app.widthPolicy();
  const auto displayedCount =
    columnFirst_ < columnsInWindow ? std::min(columnCount_, columnsInWindow - columnFirst_) : std::size_t{1};
  std::vector<TableColumn<CsvTableRow>> columns;

  columns.reserve(columnCount_ + 1);
  columns.push_back({{1, 1}, displayText("Record", policy), RECORD_COLUMN_WIDTH, [policy](const CsvTableRow &row) {
                       return displayText(std::to_string(row.record->ordinal + 1), policy);
                     }});

  for (std::size_t index = 0; index < displayedCount; ++index) {
    const auto column = columnFirst_ + index;
    const auto columnWidth = std::max(1, (width - RECORD_COLUMN_WIDTH) / static_cast<int>(displayedCount));
    const auto previewBytes = std::min(PREVIEW_BYTES, static_cast<std::size_t>(std::max(4, columnWidth - 1)));

    columns.push_back(
      {{column + 2, 1},
       displayText("Column " + std::to_string(column + 1), policy),
       columnWidth,
       [column, policy, previewBytes](const CsvTableRow &row) {
         return displayText(
           column < row.record->cells.size() ? csvCellPreview(row.record->cells[column], previewBytes) : "", policy);
       }});
  }

  VirtualTableOptions options;

  options.width_policy = policy;
  options.normal = {.foreground = palette.foreground, .background = palette.background};
  options.selected = {.foreground = palette.foreground, .background = palette.selection, .bold = true};
  options.header = {.foreground = palette.heading, .background = palette.background, .bold = true};
  options.max_columns = MAX_COLUMN_PAGE + 1;
  options.max_prepared_cells = 64 * (MAX_COLUMN_PAGE + 1);
  options.max_prepared_text_bytes = PRESENTATION_BYTES / 2;
  checked(setVirtualTableColumns(app.tree(), table_.node(), std::span<const TableColumn<CsvTableRow>>(columns)));
  checked(setVirtualTableOptions(app.tree(), table_.node(), options));
  columnsChanged_ = false;

  const bool pages = columnsInWindow > columnCount_;
  const auto focused = checked(app.router().focused());

  if (!pages && (focused == previousColumns_.node() || focused == nextColumns_.node()))
    focusTableOrRetry(app);

  checked(app.tree().setVisible(columnsRow_.node(), pages));
  setLabel(app, columnsText_,
           std::to_string(columnFirst_ + 1) + "–" +
             std::to_string(std::min(columnFirst_ + columnCount_, columnsInWindow)) + " / " +
             std::to_string(columnsInWindow));
}

void CsvTableController::refreshDetails() {
  const auto cell = selectedCell();
  const auto offset = state_ ? std::min(state_->cellOffset, cell.size()) : 0;
  const auto count = scalarPrefix(cell.substr(offset), cellPartBytes_);
  const auto ordinal = state_ && state_->window && state_->row < state_->window->rows().size()
                         ? state_->window->rows()[state_->row].ordinal + 1
                         : 0;

  const bool parts = count < cell.size();
  const auto focused = checked(app_->router().focused());

  if (!parts && (focused == previousPart_.node() || focused == nextPart_.node()))
    focusTableOrRetry(*app_);

  checked(app_->tree().setVisible(previousPart_.node(), parts));
  checked(app_->tree().setVisible(nextPart_.node(), parts));

  auto heading = ordinal ? "Cell R" + std::to_string(ordinal) + " C" + std::to_string(state_->column + 1)
                         : std::string("Select a cell");

  if (parts) {
    const auto progress =
      static_cast<unsigned>(100.0 * static_cast<double>(offset + count) / static_cast<double>(cell.size()));

    heading += " | " + std::to_string(progress) + "%";
  }

  setLabel(*app_, cellHeading_, std::move(heading));

  setLabel(*app_, cellText_, csvCellPreview(cell.substr(offset, count), count));
}

void CsvTableController::service(Application &app, int width, const ThemePalette &palette) {
  if (sourceSwitch_)
    hideTable(app);

  if (retry_ && state_)
    submit();

  checked(latest_.service());

  if (publish_ && !pendingModel_) {
    if (modelRevision_ == std::numeric_limits<std::uint64_t>::max())
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV model revision exhausted");

    if (state_ && candidate_) {
      if (candidate_ != state_->window)
        checked(setVirtualTableFirst(app.tree(), table_.node(), 0));

      pendingModel_ = CsvWindowModel::create(candidate_, ++modelRevision_);
    } else {
      pendingModel_ = std::make_shared<EmptySnapshot>(++modelRevision_);
    }

    candidate_.reset();
    publish_ = false;
  }

  if (pendingModel_ && !published_) {
    auto source = checked(model_.managed());
    auto publisher = checked(source.publisher());
    const auto sent = publisher.publish(pendingModel_);

    if (sent)
      published_ = true;
    else if (sent.error() != SchedulerError::WOULD_BLOCK && sent.error() != SchedulerError::NO_MEMORY)
      throw ReaderError(ErrorCode::IO_ERROR, "Could not publish the finite table model");
  }

  if (!state_)
    return;

  refreshColumns(app, width, palette);
  refreshDetails();

  if (selectionDirty_ && state_->window && state_->row < state_->window->rows().size()) {
    const auto id = RowId{state_->window->rows()[state_->row].ordinal + 1, state_->epoch};

    std::optional<RowId> selected;

    checked(app.tree().read(table_.node(), [&](const auto &table) {
      selected = table.selection();
    }));

    if (selected != id)
      checked(setVirtualTableSelection(app.tree(), table_.node(), id));

    selectionDirty_ = false;
  }

  if (state_->bookmarkReveal && tableReady() && state_->window && state_->row < state_->window->rows().size()) {
    RowRange visible;

    checked(app.tree().read(table_.node(), [&](const auto &table) {
      visible = table.visibleRange();
    }));
    const auto capacity = std::max<std::size_t>(1, visible.count);

    if (state_->row < visible.first)
      checked(setVirtualTableFirst(app.tree(), table_.node(), state_->row));
    else if (state_->row >= visible.first + capacity)
      checked(setVirtualTableFirst(app.tree(), table_.node(), state_->row - capacity + 1));

    state_->bookmarkReveal = false;
  }

  if (restoreTableFocus_ && tableReady()) {
    const auto focused = checked(app.router().focused());

    if (focused == retryButton_.node())
      checked(app.router().setFocus(table_.node()));

    restoreTableFocus_ = false;
  }

  refreshControls(app);
}

void CsvTableController::focusTableOrRetry(Application &app) {
  if (tableReady()) {
    checked(app.router().setFocus(table_.node()));
  } else {
    checked(app.tree().setVisible(recoveryRow_.node(), true));
    checked(app.router().setFocus(retryButton_.node()));
    restoreTableFocus_ = true;
  }
}

bool CsvTableController::restoreBookmark(TableBookmarkPosition position) {
  if (!state_ || pendingModel_)
    return false;
  if (state_->total && position.record >= *state_->total)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark record is outside the table.");
  if (state_->window && !sourceSwitch_) {
    const auto &rows = state_->window->rows();
    const auto found = std::ranges::find(rows, position.record, &CsvFileRecord::ordinal);

    if (found != rows.end()) {
      if (position.column >= found->cells.size())
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Bookmark column is outside the record.");
      if (pending_ || retry_)
        cancel();
      state_->bookmarkTarget.reset();
      state_->row = static_cast<std::size_t>(found - rows.begin());
      state_->column = static_cast<std::size_t>(position.column);
      state_->cellOffset = 0;
      state_->bookmarkReveal = true;
      selectionDirty_ = columnsChanged_ = true;
      return true;
    }
  }

  request(position.record);
  state_->bookmarkTarget = position;
  return true;
}

bool CsvTableController::tableReady() const {
  // Empty EOF has no CsvWindow. Source-switch acknowledgement still gates its
  // already prepared empty model, just as it gates a nonempty snapshot.
  const bool emptyEnd = state_ && state_->total == std::optional<std::uint64_t>{0} && !pending_ && !retry_;

  return !sourceSwitch_ && !revealPending_ && (snapshot_ || emptyEnd);
}

void CsvTableController::refreshControls(Application &app) {
  const bool loading = pending_ || retry_ || pendingModel_ || publish_;
  const bool recovery = !tableReady() || loading || !state_->error.empty();
  const auto focused = checked(app.router().focused());

  // Retire controls only after moving their exact focus to an eligible reading target.
  if (!recovery && (focused == retryButton_.node() || focused == cancelButton_.node()))
    focusTableOrRetry(app);

  checked(app.tree().setVisible(recoveryRow_.node(), recovery));
}

void CsvTableController::hideTable(Application &app) {
  checked(app.tree().setVisible(recoveryRow_.node(), true));

  const auto focused = checked(app.router().focused());

  if (focused == table_.node()) {
    // Keep the reading context eligible while the prepared frame changes namespace/schema.
    checked(app.router().setFocus(retryButton_.node()));
    restoreTableFocus_ = true;
  }

  checked(app.tree().setVisible(table_.node(), false));
}

bool CsvTableController::input(Application &app, const InputEvent &event) {
  if (!state_)
    return false;

  if (const auto *text = std::get_if<TextInputEvent>(&event); text && !text->modifiers.alt) {
    if (text->scalar == U'[' || text->scalar == U']') {
      shiftCellPart(text->scalar == U']');

      return true;
    }
  }

  if (const auto *mouse = std::get_if<MouseInputEvent>(&event);
      mouse && mouse->action == MouseAction::SCROLL &&
      (mouse->button == MouseButton::WHEEL_UP || mouse->button == MouseButton::WHEEL_DOWN)) {
    if (!state_->window || state_->window->rows().empty())
      return true;

    const auto rows = state_->window->rows().size();

    if (mouse->button == MouseButton::WHEEL_UP)
      state_->row = state_->row ? state_->row - 1 : 0;
    else
      state_->row = std::min(rows - 1, state_->row + 1);

    state_->cellOffset = 0;
    selectionDirty_ = true;
    checked(setVirtualTableFirst(app.tree(), table_.node(), state_->row));

    return true;
  }

  const auto *key = std::get_if<KeyEvent>(&event);

  if (!key || key->action == KeyAction::RELEASE || key->modifiers.alt || key->modifiers.control || key->modifiers.super)
    return false;

  const auto count = state_->window ? state_->window->rows().size() : 0;

  switch (key->key) {
  case InputKey::PAGE_DOWN:
    next();

    return true;
  case InputKey::PAGE_UP:
    previous();

    return true;
  case InputKey::HOME:
    request(0);

    return true;
  case InputKey::END:
    if (state_->total) {
      if (*state_->total)
        request(*state_->total - 1);
    } else {
      state_->error = "Total unknown: use Next window to continue; End does not scan the whole file.";
    }

    return true;
  case InputKey::UP:
    if (state_->row)
      --state_->row;

    break;
  case InputKey::DOWN:
    if (state_->row + 1 < count)
      ++state_->row;

    break;
  case InputKey::LEFT:
    if (state_->column)
      --state_->column;
    columnsChanged_ = true;

    break;
  case InputKey::RIGHT:
    if (state_->window) {
      std::size_t columns = 0;

      for (const auto &row : state_->window->rows())
        columns = std::max(columns, row.cells.size());

      if (state_->column + 1 < columns)
        ++state_->column;
    }
    columnsChanged_ = true;

    break;
  default:
    if (key->key == InputKey::CHARACTER && key->scalar == U'[') {
      shiftCellPart(false);

      return true;
    }

    if (key->key == InputKey::CHARACTER && key->scalar == U']') {
      shiftCellPart(true);

      return true;
    }

    return false;
  }

  state_->cellOffset = 0;
  selectionDirty_ = true;

  RowRange visible;

  checked(app.tree().read(table_.node(), [&](const auto &table) {
    visible = table.visibleRange();
  }));

  const auto capacity = std::max<std::size_t>(1, visible.count);

  if (state_->row < visible.first)
    checked(setVirtualTableFirst(app.tree(), table_.node(), state_->row));
  else if (state_->row >= visible.first + capacity)
    checked(setVirtualTableFirst(app.tree(), table_.node(), state_->row - capacity + 1));

  return true;
}

std::string CsvTableController::status() const {
  if (!state_)
    return {};

  if (!state_->error.empty())
    return sanitizeText(state_->error);

  const auto first = state_->window ? state_->window->info().firstRecord : state_->target;
  const auto count = state_->window ? state_->window->rows().size() : 0;

  return (pending_ ? "Loading record " + std::to_string(state_->target + 1) + " (byte " +
                       std::to_string(state_->scannedByteOffset) + ") | "
                   : std::string{}) +
         "records " + std::to_string(count ? first + 1 : 0) + "–" + std::to_string(first + count) + " / " +
         (state_->total ? std::to_string(*state_->total) : "unknown total") + " | " +
         std::string(textEncodingName(state_->encoding));
}

bool CsvTableController::command(Application &app, std::string_view command) {
  if (!state_)
    return false;

  const std::array<std::pair<std::string_view, InputKey>, 7> commands{{{"up", InputKey::UP},
                                                                       {"down", InputKey::DOWN},
                                                                       {"previous-page", InputKey::PAGE_UP},
                                                                       {"next-page", InputKey::PAGE_DOWN},
                                                                       {"scroll-page", InputKey::PAGE_DOWN},
                                                                       {"beginning", InputKey::HOME},
                                                                       {"ending", InputKey::END}}};

  for (const auto &[name, key] : commands)
    if (command == name)
      return input(app, KeyEvent{.key = key});

  return false;
}

std::expected<void, ManagedError> CsvTableController::focus() {
  if (sourceSwitch_ || revealPending_) {
    checked(app_->tree().setVisible(recoveryRow_.node(), true));
    restoreTableFocus_ = true;

    return retryButton_.focus();
  }

  return table_.focus();
}

Node<VirtualTable<CsvTableRow>> CsvTableController::view() const noexcept {
  return table_.node();
}
} // namespace reader
