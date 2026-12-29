// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <functional>
#include <memory>
#include <portals/layout_snapshot.hpp>
#include <portals/ui.hpp>
#include <reader/bookmarks.hpp>
#include <reader/theme.hpp>
#include <string>
#include <vector>

namespace reader {
/** @brief Owning modal data retained across terminal/scene replacement; no UI nodes or callbacks. */
struct BookmarkDialogState {
  std::vector<Bookmark> entries; ///< Owning current-book snapshot, ordered as returned by the domain store.
  /** @brief Owning heading, unfinished rename text and separate operation diagnostic.
   * bookTitle identifies the document; draft survives scene replacement; error is displayed independently of rows.
   */
  std::string bookTitle, draft, error;
  /** @brief Zero-based selected/first entry indices and positive accepted viewport capacity.
   * selected identifies the highlighted entry; first is its visible range origin; visibleItems counts two-line items.
   */
  std::size_t selected{}, first{}, visibleItems{1};
  std::uint64_t bookGeneration{}; ///< Loaded source generation fencing the modal snapshot and domain callbacks.
  /** @brief Stable operation targets retained across resize, with zero denoting an inactive operation.
   * editingId is captured when renaming begins; deletingId is captured before confirmation, independently of selection.
   */
  BookmarkId editingId{}, deletingId{};
  /** @brief Pending open/reload intent, retained modal intent and the two exclusive editing modes.
   * requested is consumed by service(); visible survives retirement and is not a mounted-node observation.
   * editing enables the name editor; confirmingDelete requires explicit confirmation before erasing deletingId.
   */
  bool requested{}, visible{}, editing{}, confirmingDelete{};
  portals::CellSize viewport{80, 24}; ///< Most recently supplied terminal columns/rows for responsive measurement.
  ThemePalette palette{resolveReaderTheme(ThemeMode::DARK)}; ///< Committed owning colors copied by service().
};

/** @brief Owning synchronous UI-thread operations for an already resolved current-book context.
 * Callbacks must not retain borrowed names or widgets; weak domain captures avoid ownership cycles.
 * jump queues restoration outside widget borrows, rather than replacing the active scene during dispatch.
 */
struct BookmarkDialogCallbacks {
  std::function<std::vector<Bookmark>()> load; ///< Required loader returning an owning current-book snapshot.
  std::function<BookmarkId()> add;      ///< Required capture/persistence operation returning the new stable nonzero ID.
  std::function<void(BookmarkId)> jump; ///< Required queued restore intent for the selected exact ID.
  /** @brief Required exact-ID rename; the name is borrowed only for this call. */
  std::function<void(BookmarkId, const std::string &)> rename;
  std::function<void(BookmarkId)> erase; ///< Required exact-ID delete after explicit confirmation.
  std::function<void()> closed; ///< Optional dismissal notification; the owner defers any return-focus request.
};

/** @brief Prepared owning bookmark rows; paint performs no state, source or filesystem work. */
class BookmarkRows final : public portals::SizedWidget {
public:
  /** @brief Retain only shared UI values; the widget owns its prepared draw commands.
   * @param state UI-owned values; mutations and preparation are serialized by the host. */
  explicit BookmarkRows(std::shared_ptr<BookmarkDialogState> state);
  /** @brief Measure a finite two-line list responsive to the latest terminal height.
   * @param available Offered cells. @return A bounded responsive list extent. */
  std::expected<portals::CellSize, portals::TreeError> measure(portals::CellSize available) override;
  /** @brief Accept local bounds without accessing the tree or source.
   * @param area Allocated cells. @return Success or invalid geometry. */
  std::expected<void, portals::TreeError> arrange(portals::CellRect area) override;
  /** @brief Build owning sanitized grapheme runs before painting, using accepted native geometry.
   * @param geometry Accepted native geometry. @param policy Complete terminal width policy. */
  void prepare(const portals::NodeGeometry &geometry, portals::WidthPolicy policy);
  /** @brief Submit only prepared drawing commands; no domain state or text is read here.
   * @param context Current paint sink. @return Checked prepared-command submission. */
  std::expected<void, portals::TreeError> paint(portals::PaintContext &context) override;

private:
  struct Run {
    portals::CellPoint point;
    portals::GraphemeText text;
    portals::CellStyle style;
  };

  std::shared_ptr<BookmarkDialogState> state_;
  portals::CellRect bounds_, selected_;
  portals::CellStyle background_, selection_;
  std::vector<Run> runs_;
};

/** @brief Scene-owned bookmark modal; only its value state survives scene replacement. */
class BookmarkDialogController final : public std::enable_shared_from_this<BookmarkDialogController> {
public:
  /** @brief Retain shared values and owning callbacks without retaining any model or widget borrow.
   * @param state Persistent nonnull UI values, shared with replacement scenes.
   * @param callbacks Required owning synchronous UI-thread operations; only closed may be empty.
   */
  BookmarkDialogController(std::shared_ptr<BookmarkDialogState> state, BookmarkDialogCallbacks callbacks);
  /** @brief Compose one scene-owned native modal with weak controller callbacks.
   * @return One single-use initially closed modal recipe. Call after shared ownership is established. */
  portals::ui::Description<portals::Dialog> description();
  /** @brief Request a reload and modal opening after the owner has resolved the book context.
   * @param generation Current source generation. @param title Owning document identity for the heading. */
  void request(std::uint64_t generation, std::string title);
  /** @brief Inspect actual native modal state without relying on retained visibility intent.
   * @return False before mounting, otherwise the checked native open state; host query failures throw ReaderError.
   */
  bool opened() const;
  /** @brief Synchronize native refs and pending opening between frames on the UI thread.
   * @param app Borrowed live UI host; no reference is retained.
   * @param palette Current committed colors.
   * @param viewport Terminal columns and rows.
   */
  void service(portals::Application &app, const ThemePalette &palette, portals::CellSize viewport);
  /** @brief Handle modal navigation before native dispatch while leaving Tab and name editing native.
   * @param app Borrowed live UI host.
   * @param event Current modal input, borrowed only during this call.
   * @return True when consumed, false for native dispatch, or the router's TreeError.
   */
  std::expected<bool, portals::TreeError> input(portals::Application &app, const portals::InputEvent &event);
  /** @brief Prepare cached rows and mouse geometry from the current accepted layout.
   * @param app Borrowed live UI host.
   * @param snapshot Accepted native geometry; no node/widget borrow is retained.
   * @return Success after preparing the list, or the original tree access/callback error.
   */
  std::expected<void, portals::TreeError> prepare(portals::Application &app, const portals::LayoutSnapshot &snapshot);
  /** @brief Apply pending focus only after its target has accepted layout.
   * @param app Associated UI host; no reference is retained.
   * @return Success when no focus is pending or restoration succeeds, otherwise CALLBACK_FAILED.
   */
  std::expected<void, portals::TreeError> completedLayout(portals::Application &app);
  /** @brief Retain edit text, target IDs and modal intent before retiring this controller's scene.
   * Subsequent dismissal of this old scene cannot clear the shared replacement-scene intent.
   */
  void checkpoint();
  /** @brief Dismiss the current modal and return focus through the owner callback. */
  void close();

private:
  enum class Focus {
    LIST,
    NAME,
    DELETE_BUTTON
  };
  BookmarkId selectedId() const;
  void reload(std::optional<BookmarkId> select = {});
  void add();
  void activate();
  void beginRename();
  void rename();
  void beginDelete();
  void erase();
  void cancelEdit();
  void move(long long amount);
  void fail(const std::exception &error);
  std::shared_ptr<BookmarkDialogState> state_;
  BookmarkDialogCallbacks callbacks_;
  portals::ui::Ref<portals::Dialog> dialog_;
  portals::ui::Ref<BookmarkRows> rows_;
  portals::ui::Ref<portals::Label> title_, counter_, error_, errorDetail_, question_;
  portals::ui::Ref<portals::Column> actions_, editor_, confirmation_;
  portals::ui::Ref<portals::LineEdit> name_;
  portals::ui::Ref<portals::Button> open_, add_, rename_, erase_, close_, save_, cancel_, confirm_, keep_;
  portals::CellRect listArea_;
  std::optional<Focus> focus_;
  bool resetName_{}, retiring_{}, dirty_{true};
};
} // namespace reader
