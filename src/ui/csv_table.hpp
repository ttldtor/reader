// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <portals/background.hpp>
#include <portals/ui.hpp>
#include <reader/bookmarks.hpp>
#include <reader/csv_window_model.hpp>
#include <reader/theme.hpp>

namespace reader {
/** @brief Recognize the explicit CSV/TSV extension without opening the file.
 * @param path Native candidate path. @return Comma/tab policy, or no delimited-table extension.
 */
std::optional<DelimitedTextDelimiter> delimitedFileDelimiter(const std::filesystem::path &path);

/** @brief UI-owned domain state retained across native scene/terminal replacement.
 * Contains no node, callback, executor or native read session. Worker jobs retain only reader.
 */
struct CsvTableState {
  std::shared_ptr<CsvFileReader> reader;         ///< Serialized worker backend; UI never calls advance directly.
  std::shared_ptr<const CsvWindow> window;       ///< Last accepted immutable finite window.
  std::uint64_t epoch{}, generation{}, target{}; ///< Source identity and monotonic navigation intent.
  std::uint64_t scannedByteOffset{};             ///< Exact bounded replay progress, never a record-count estimate.
  TextEncoding encoding{TextEncoding::AUTO};     ///< Requested policy; AUTO remains provisional.
  std::size_t row{}, column{}, cellOffset{};     ///< Local selection and bounded full-cell detail cursor.
  std::vector<std::uint64_t> previous;           ///< At most 128 previous accepted window starts.
  std::optional<TableBookmarkPosition>
    bookmarkTarget;      ///< Unaccepted explicit target retained across scene replacement.
  bool bookmarkReveal{}; ///< Explicit selection still needs viewport admission after the next prepared frame.
  std::optional<std::uint64_t> total; ///< Exact EOF proof only; absent while total is unknown.
  std::string error;                  ///< Bounded diagnostic; the old accepted window remains readable on failure.
};

/** @brief Scene-owned table binding. All methods and destruction belong to the UI thread.
 * The borrowed executor outlives this controller; jobs retain only worker-safe data/publishers.
 */
class CsvTableController final : public std::enable_shared_from_this<CsvTableController> {
public:
  /** @param budget Shared aggregate root. @param executor Borrowed host service, never stopped here. */
  CsvTableController(std::shared_ptr<portals::SourceBudget> budget, portals::BackgroundExecutor &executor);
  ~CsvTableController(); ///< Cancel this binding and revoke delivery; never join the host worker.
  /** @return Cold single-scene recipe with finite table, column pages and full-cell detail parts. */
  portals::ui::Description<portals::Column> describe();
  /** @param app Live application whose scheduler outlives this binding. */
  void attach(portals::Application &app);
  /** @param state New source/domain owner, or null when displaying another format.
   * @return Whether the source identity changed and visibility needs updating.
   */
  bool setSource(std::shared_ptr<CsvTableState> state);
  /** @param app UI host. @param width Available terminal columns. @param palette Current Reader palette.
   * Retry bounded admission and refresh presentation between frames; never perform source I/O.
   */
  void service(portals::Application &app, int width, const ThemePalette &palette);
  /** @param app UI host. @param event Reading-pane input only. @return Whether table navigation consumed it. */
  bool input(portals::Application &app, const portals::InputEvent &event);
  /** @param app UI host. @param command Resolved reading keymap command.
   * @return Whether finite table navigation handled it; no shortcut binding is inferred.
   */
  bool command(portals::Application &app, std::string_view command);
  /** @brief Admit a bounded logical bookmark target and reveal its selection.
   * @param position Logical record/column of an explicit named bookmark.
   * @return True once a bounded seek/selection is admitted; false while a model publication must finish.
   * Supersedes unfinished bookmark seeks without scanning on the UI thread. Invalid known coordinates throw.
   */
  bool restoreBookmark(TableBookmarkPosition position);
  /** @brief Cancel unaccepted worker/model work, retaining the displayed window.
   * A model publication already accepted by the scheduler completes its transaction first.
   */
  void cancel();
  /** @return Honest global record range, loading/error and known/unknown total, with no I/O. */
  std::string status() const;
  /** @return Focus admission for the finite table, or checked managed failure. */
  std::expected<void, portals::ManagedError> focus();
  /** @return Scene-local table observer for host geometry/paint inspection; never pins domain data. */
  portals::Node<portals::VirtualTable<CsvTableRow>> view() const noexcept;

  portals::ui::Ref<portals::Column> body;       ///< Scene-local root, visible only for a CSV/TSV book.
  portals::ui::Ref<portals::Label> statusLabel; ///< Host status target, updated with the prepared table frame.

private:
  struct Delivery;
  class Job;
  void request(std::uint64_t target);
  void submit();
  void accept(std::shared_ptr<const Delivery> delivery);
  void prepared(const portals::ModelFrame<CsvTableRow> &frame);
  void commit(std::shared_ptr<const CsvWindow> window);
  void next();
  void previous();
  void shiftColumn(bool forward);
  void shiftCellPart(bool forward);
  void refreshColumns(portals::Application &app, int width, const ThemePalette &palette);
  void refreshDetails();
  void refreshControls(portals::Application &app);
  void focusTableOrRetry(portals::Application &app);
  bool tableReady() const;
  void hideTable(portals::Application &app);
  std::string_view selectedCell() const;

  portals::SourceCredit credit_; // Presentation owners die before this allowance.
  std::shared_ptr<portals::SourceBudget> budget_;
  portals::BackgroundLatest latest_;
  portals::UiScope scope_;
  portals::Subscription subscription_;
  portals::Publisher<Delivery> publisher_;
  portals::ui::Model<CsvTableRow> model_;
  std::shared_ptr<CsvTableState> state_;
  std::shared_ptr<const CsvWindowModel> snapshot_;
  std::shared_ptr<const CsvWindow> candidate_;
  std::shared_ptr<const portals::ModelSnapshot<CsvTableRow>> pendingModel_;
  portals::Application *app_{};
  portals::ui::Ref<portals::VirtualTable<CsvTableRow>> table_;
  portals::ui::Ref<portals::Button> retryButton_;
  portals::ui::Ref<portals::Button> cancelButton_, previousPart_, nextPart_;
  portals::ui::Ref<portals::Button> previousColumns_, nextColumns_;
  portals::ui::Ref<portals::Row> recoveryRow_, columnsRow_;
  portals::ui::Ref<portals::Label> cellHeading_, cellText_, columnsText_;
  std::uint64_t modelRevision_{1};
  std::size_t columnFirst_{}, columnCount_{1}, cellPartBytes_{32};
  int width_{};
  ThemePalette palette_{};
  bool pending_{}, retry_{}, publish_{}, published_{}, sourceSwitch_{}, revealPending_{}, selectionDirty_{},
    columnsChanged_{true}, restoreTableFocus_{};
};
} // namespace reader
