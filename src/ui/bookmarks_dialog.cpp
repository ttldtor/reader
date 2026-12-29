// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "bookmarks_dialog.hpp"
#include <algorithm>
#include <cmath>
#include <portals/application.hpp>
#include <reader/text.hpp>
#include <span>
#include <utility>

namespace reader {
namespace {
using namespace portals;
constexpr int ITEM_LINES = 2;
constexpr int MAX_LIST_LINES = 8;
constexpr int MIN_LIST_LINES = 2;
constexpr int RESERVED_PANEL_LINES = 14;
constexpr int PANEL_HORIZONTAL_INSET = 6;
constexpr int MAX_LIST_COLUMNS = 96;
constexpr int PANEL_FRAME_COLUMNS = 2;
constexpr std::size_t NAME_BYTES = BookmarkLimits{}.maxTitleBytes;

template <typename Value, typename Error> Value checked(std::expected<Value, Error> result, const char *message) {
  if (!result) {
    throw ReaderError(ErrorCode::IO_ERROR, message);
  }

  return std::move(*result);
}

template <typename Error> void checked(std::expected<void, Error> result, const char *message) {
  if (!result) {
    throw ReaderError(ErrorCode::IO_ERROR, message);
  }
}

GraphemeText clipped(std::string_view bytes, int columns, WidthPolicy policy, bool ellipsis = true) {
  auto text = checked(GraphemeText::from(sanitizeText(bytes), policy), "Invalid bookmark display text.");
  auto prefix = text.clipPrefix(std::max(0, columns));
  std::string result(text.bytes().substr(0, prefix.byte_end));

  if (ellipsis && prefix.byte_end < text.bytes().size() && columns > 0) {
    const auto marker = checked(GraphemeText::from("…", policy), "Invalid bookmark clipping marker.");

    if (marker.measure() <= columns) {
      prefix = text.clipPrefix(columns - marker.measure());
      result = std::string(text.bytes().substr(0, prefix.byte_end)) + "…";
    }
  }

  return checked(GraphemeText::from(result, policy), "Invalid clipped bookmark text.");
}
} // namespace

BookmarkRows::BookmarkRows(std::shared_ptr<BookmarkDialogState> state)
    : SizedWidget(portals::DEFAULT_CONTENT_POLICY), state_(std::move(state)) {
}

std::expected<portals::CellSize, portals::TreeError> BookmarkRows::measure(portals::CellSize available) {
  const auto size = available.normalized();
  const auto lines = std::clamp(state_->viewport.height - RESERVED_PANEL_LINES, MIN_LIST_LINES, MAX_LIST_LINES);

  return portals::CellSize{size.width, std::min(size.height, lines)};
}

std::expected<void, portals::TreeError> BookmarkRows::arrange(portals::CellRect area) {
  const auto bounds = portals::CellRect::from({}, area.size());

  if (!bounds) {
    return std::unexpected(portals::TreeError::INVALID_GEOMETRY);
  }

  bounds_ = *bounds;

  return {};
}

void BookmarkRows::prepare(const portals::NodeGeometry &geometry, portals::WidthPolicy policy) {
  runs_.clear();
  selected_ = {};
  background_ = computedStyle() ? computedStyle()->normal
                                : portals::CellStyle{.foreground = state_->palette.foreground,
                                                     .background = state_->palette.background};
  selection_ = {.foreground = state_->palette.foreground, .background = state_->palette.selection, .bold = true};

  const auto visible = geometry.valid ? geometry.surface.intersection(geometry.clip) : portals::CellRect{};

  state_->visibleItems = static_cast<std::size_t>(std::max(1, visible.size().height / ITEM_LINES));

  if (visible.empty()) {
    return;
  }

  const portals::CellPoint origin{visible.origin().x - geometry.surface.origin().x,
                                  visible.origin().y - geometry.surface.origin().y};
  const auto append = [&](int line, std::string_view bytes, portals::CellStyle style, int inset = 0) {
    runs_.push_back({{origin.x + inset, origin.y + line}, clipped(bytes, visible.size().width - inset, policy), style});
  };

  if (state_->entries.empty()) {
    append(0, "No bookmarks yet.", background_);

    if (visible.size().height > 1) {
      append(1, "Add the current reading position.", background_);
    }

    state_->first = state_->selected = 0;

    return;
  }

  state_->selected = std::min(state_->selected, state_->entries.size() - 1);
  state_->first = std::min(state_->first, state_->selected);

  if (state_->selected - state_->first >= state_->visibleItems) {
    state_->first = state_->selected - state_->visibleItems + 1;
  }

  for (std::size_t row = 0; row < state_->visibleItems && state_->first + row < state_->entries.size(); ++row) {
    const auto index = state_->first + row;
    const auto &entry = state_->entries[index];
    const auto line = static_cast<int>(row) * ITEM_LINES;
    const bool selected = index == state_->selected;
    auto style = selected ? selection_ : background_;

    if (selected) {
      const auto selection = portals::CellRect::from(
        {origin.x, origin.y + line}, {visible.size().width, std::min(ITEM_LINES, visible.size().height - line)});

      if (!selection) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Bookmark selection geometry overflow.");
      }

      selected_ = *selection;
    }

    append(line, selected ? ">" : " ", style);
    append(line, entry.title, style, 2);

    if (line + 1 >= visible.size().height) {
      continue;
    }

    if (!selected) {
      style.foreground = state_->palette.muted;
    }

    const auto fallback = entry.presentation.view == BookmarkView::SOURCE  ? "Source view"
                          : entry.presentation.view == BookmarkView::TABLE ? "Table view"
                                                                           : "Reading view";

    append(line + 1, entry.excerpt.empty() ? std::string_view(fallback) : std::string_view(entry.excerpt), style, 2);
  }
}

std::expected<void, portals::TreeError> BookmarkRows::paint(portals::PaintContext &context) {
  const portals::RenderCommand background = portals::FillCommand{bounds_, bounds_, background_};

  if (auto result = context.submit(std::span(&background, 1)); !result) {
    return result;
  }

  if (!selected_.empty()) {
    const portals::RenderCommand selection = portals::FillCommand{selected_, bounds_, selection_};

    if (auto result = context.submit(std::span(&selection, 1)); !result) {
      return result;
    }
  }

  for (const auto &run : runs_) {
    const portals::RenderCommand text = portals::TextCommand{run.point, run.text, bounds_, run.style};

    if (auto result = context.submit(std::span(&text, 1)); !result) {
      return result;
    }
  }

  return {};
}

BookmarkDialogController::BookmarkDialogController(std::shared_ptr<BookmarkDialogState> state,
                                                   BookmarkDialogCallbacks callbacks)
    : state_(std::move(state)), callbacks_(std::move(callbacks)) {
  if (!state_ || !callbacks_.load || !callbacks_.add || !callbacks_.jump || !callbacks_.rename || !callbacks_.erase) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Incomplete bookmark dialog configuration.");
  }
}

portals::ui::Description<portals::Dialog> BookmarkDialogController::description() {
  const auto weak = weak_from_this();
  const auto action = [weak](auto operation) {
    return [weak, operation] {
      if (const auto self = weak.lock()) {
        (self.get()->*operation)();
      }
    };
  };

  return portals::ui::dialog(
           dialog_, "Bookmarks",
           portals::ui::vbox(
             portals::ui::label(title_, "").height(1).flexX(1), portals::ui::label(counter_, "").height(1).flexX(1),
             portals::ui::custom<BookmarkRows>(rows_, state_)
               .onEvent([](BookmarkRows &,
                           const portals::RoutedEvent &) -> std::expected<portals::EventReply, portals::TreeError> {
                 return portals::EventReply::IGNORED;
               })
               .flexX(1),
             portals::ui::vbox(
               actions_,
               portals::ui::hbox(
                 portals::ui::button(open_, "Open", action(&BookmarkDialogController::activate)),
                 portals::ui::button(add_, "Add", action(&BookmarkDialogController::add)),
                 portals::ui::button(rename_, "Rename F2", action(&BookmarkDialogController::beginRename))),
               portals::ui::hbox(
                 portals::ui::button(erase_, "Delete Del", action(&BookmarkDialogController::beginDelete)),
                 portals::ui::button(close_, "Close", action(&BookmarkDialogController::close)))),
             portals::ui::vbox(
               editor_, portals::ui::label("Bookmark name"),
               portals::ui::lineEdit(name_, state_->draft,
                                     portals::ui::LineEditConfig{
                                       .options = {.limits = {NAME_BYTES, NAME_BYTES, NAME_BYTES, NAME_BYTES * 2}}})
                 .flexX(1),
               portals::ui::hbox(portals::ui::button(save_, "Save", action(&BookmarkDialogController::rename)),
                                 portals::ui::button(cancel_, "Cancel", action(&BookmarkDialogController::cancelEdit))))
               .visible(false),
             portals::ui::vbox(
               confirmation_, portals::ui::label(question_, "Delete this bookmark?"),
               portals::ui::hbox(portals::ui::button(confirm_, "Delete", action(&BookmarkDialogController::erase)),
                                 portals::ui::button(keep_, "Keep", action(&BookmarkDialogController::cancelEdit))))
               .visible(false),
             portals::ui::label(error_, "").height(1).flexX(1).visible(false),
             portals::ui::label(errorDetail_, "").height(1).flexX(1).visible(false))
             .flexX(1),
           portals::DialogOptions{.maximumPanelSize = {MAX_LIST_COLUMNS + PANEL_FRAME_COLUMNS, 24},
                                  .closeOnEscape = false})
    .onDismiss([weak](portals::DialogDismissReason) {
      if (const auto self = weak.lock(); self && !self->retiring_) {
        self->state_->visible = self->state_->requested = false;
        self->state_->editing = self->state_->confirmingDelete = false;
        self->state_->editingId = self->state_->deletingId = 0;

        if (self->callbacks_.closed) {
          self->callbacks_.closed();
        }
      }
    });
}

void BookmarkDialogController::request(std::uint64_t generation, std::string title) {
  if (state_->bookGeneration != generation) {
    state_->entries.clear();
    state_->selected = state_->first = 0;
    state_->editing = state_->confirmingDelete = false;
    state_->editingId = state_->deletingId = 0;
    state_->draft.clear();
  }

  listArea_ = {};
  state_->bookGeneration = generation;
  state_->bookTitle = std::move(title);
  state_->requested = true;
  dirty_ = true;
}

bool BookmarkDialogController::opened() const {
  return dialog_.node() != portals::Node<portals::Dialog>{} &&
         checked(dialog_.opened(), "Could not inspect the bookmark dialog.");
}

void BookmarkDialogController::service(portals::Application &app, const ThemePalette &palette,
                                       portals::CellSize viewport) {
  const bool resized = state_->viewport != viewport;
  const bool recolored = state_->palette != palette;

  state_->palette = palette;
  state_->viewport = viewport;

  if (dialog_.node() == portals::Node<portals::Dialog>{} || retiring_) {
    return;
  }

  if (state_->requested) {
    state_->requested = false;

    try {
      reload(selectedId() ? std::optional(selectedId()) : std::nullopt);
      state_->error.clear();
    } catch (const std::exception &error) {
      fail(error);
    }

    state_->visible = true;
    focus_ = state_->editing ? Focus::NAME : state_->confirmingDelete ? Focus::DELETE_BUTTON : Focus::LIST;
  }

  const auto columns = std::clamp(viewport.width - PANEL_HORIZONTAL_INSET, 1, MAX_LIST_COLUMNS);
  const auto heading = clipped(state_->bookTitle, columns, app.widthPolicy());
  const auto count = state_->entries.size();

  checked(title_.text().set(heading.bytes()).result(), "Could not update the bookmark heading.");
  checked(
    counter_.text().set(std::to_string(count ? state_->selected + 1 : 0) + " / " + std::to_string(count)).result(),
    "Could not update the bookmark count.");
  checked(app.tree().setVisible(actions_.node(), !state_->editing && !state_->confirmingDelete),
          "Could not show bookmark actions.");
  checked(app.tree().setVisible(editor_.node(), state_->editing), "Could not show bookmark name editor.");
  checked(app.tree().setVisible(confirmation_.node(), state_->confirmingDelete),
          "Could not show bookmark confirmation.");
  checked(app.tree().setEnabled(rows_.node(), !state_->editing && !state_->confirmingDelete),
          "Could not update bookmark list availability.");

  for (const auto node : {open_.node(), rename_.node(), erase_.node()}) {
    checked(app.tree().setEnabled(node, count != 0), "Could not update bookmark action availability.");
  }

  if (state_->editing) {
    if (resetName_) {
      checked(name_.text().set(state_->draft).result(), "Could not restore the bookmark name.");
      resetName_ = false;
    } else {
      state_->draft = checked(name_.text().get(), "Could not retain the bookmark name.");
    }
  }

  const auto diagnostic = checked(portals::GraphemeText::from(sanitizeText(state_->error), app.widthPolicy()),
                                  "Invalid bookmark diagnostic text.");
  const auto prefix = diagnostic.clipPrefix(columns);
  const auto detail = clipped(diagnostic.bytes().substr(prefix.byte_end), columns, app.widthPolicy());

  checked(error_.text().set(diagnostic.bytes().substr(0, prefix.byte_end)).result(), "Could not show bookmark error.");
  checked(errorDetail_.text().set(detail.bytes()).result(), "Could not show bookmark error detail.");
  checked(app.tree().setVisible(error_.node(), !state_->error.empty()), "Could not update bookmark error visibility.");
  checked(app.tree().setVisible(errorDetail_.node(), !detail.bytes().empty()),
          "Could not update bookmark error detail visibility.");

  if (state_->visible && !opened()) {
    checked(dialog_.open().result(), "Could not open bookmarks.");
    focus_ = state_->editing ? Focus::NAME : state_->confirmingDelete ? Focus::DELETE_BUTTON : Focus::LIST;
  }

  if (resized) {
    listArea_ = {};
    checked(app.tree().invalidate(rows_.node(), portals::Invalidation::LAYOUT), "Could not resize bookmark rows.");
  }

  if (opened() && (dirty_ || recolored)) {
    checked(app.tree().invalidate(rows_.node(), portals::Invalidation::PAINT), "Could not repaint bookmark rows.");
  }

  dirty_ = false;
}

std::expected<bool, portals::TreeError> BookmarkDialogController::input(portals::Application &app,
                                                                        const portals::InputEvent &event) {
  if (!opened() || retiring_) {
    return false;
  }

  if (const auto *mouse = std::get_if<portals::MouseInputEvent>(&event);
      mouse && !state_->editing && !state_->confirmingDelete && listArea_.contains({mouse->column, mouse->row})) {
    if (mouse->action == portals::MouseAction::SCROLL &&
        (mouse->button == portals::MouseButton::WHEEL_UP || mouse->button == portals::MouseButton::WHEEL_DOWN)) {
      if (std::isfinite(mouse->wheelDelta) && mouse->wheelDelta > 0) {
        const auto amount = static_cast<long long>(
          std::clamp(mouse->wheelDelta, 1.0, static_cast<double>(std::max<std::size_t>(1, state_->entries.size()))));

        move(mouse->button == portals::MouseButton::WHEEL_UP ? -amount : amount);
      }

      return true;
    }

    if (mouse->action == portals::MouseAction::PRESS && mouse->button == portals::MouseButton::LEFT) {
      const auto row = static_cast<std::size_t>((mouse->row - listArea_.origin().y) / ITEM_LINES);

      if (state_->first + row < state_->entries.size()) {
        state_->selected = state_->first + row;
        dirty_ = true;
      }

      focus_ = Focus::LIST;

      return true;
    }
  }

  const auto *key = std::get_if<portals::KeyEvent>(&event);

  if (!key || key->action == portals::KeyAction::RELEASE || key->modifiers.alt || key->modifiers.control ||
      key->modifiers.super) {
    return false;
  }

  if (key->key == portals::InputKey::ESCAPE) {
    if (state_->editing || state_->confirmingDelete) {
      cancelEdit();
    } else {
      close();
    }

    return true;
  }

  const auto current = app.router().focused();

  if (!current) {
    return std::unexpected(current.error());
  }

  const bool list = *current == portals::Node<portals::Widget>(rows_.node());
  const bool name = *current == portals::Node<portals::Widget>(name_.node());

  if (state_->editing && name) {
    if (key->key == portals::InputKey::ENTER) {
      rename();

      return true;
    }

    if (key->key != portals::InputKey::UP && key->key != portals::InputKey::DOWN) {
      return false;
    }
  }

  if (!state_->editing && !state_->confirmingDelete) {
    switch (key->key) {
    case portals::InputKey::F2:
      beginRename();
      return true;
    case portals::InputKey::DELETE_KEY:
      beginDelete();
      return true;
    case portals::InputKey::UP:
      if (list) {
        move(-1);
        return true;
      }
      break;
    case portals::InputKey::DOWN:
      if (list) {
        move(1);
        return true;
      }
      break;
    case portals::InputKey::PAGE_UP:
      if (list) {
        move(-static_cast<long long>(state_->visibleItems));
        return true;
      }
      break;
    case portals::InputKey::PAGE_DOWN:
      if (list) {
        move(static_cast<long long>(state_->visibleItems));
        return true;
      }
      break;
    case portals::InputKey::HOME:
      if (list) {
        state_->selected = 0;
        dirty_ = true;

        return true;
      }
      break;
    case portals::InputKey::END:
      if (list) {
        state_->selected = state_->entries.empty() ? 0 : state_->entries.size() - 1;
        dirty_ = true;

        return true;
      }
      break;
    case portals::InputKey::ENTER:
      if (list) {
        activate();
        return true;
      }
      break;
    default:
      break;
    }
  }

  const bool reverse = key->key == portals::InputKey::LEFT || key->key == portals::InputKey::UP;

  if (reverse || key->key == portals::InputKey::RIGHT || key->key == portals::InputKey::DOWN) {
    const auto result = app.router().traverse(reverse);

    if (!result) {
      return std::unexpected(result.error());
    }

    return true;
  }

  return false;
}

std::expected<void, portals::TreeError> BookmarkDialogController::prepare(portals::Application &app,
                                                                          const portals::LayoutSnapshot &snapshot) {
  if (!opened()) {
    listArea_ = {};

    return {};
  }

  const auto geometry = snapshot.geometry(rows_.node());

  if (!geometry) {
    return std::unexpected(geometry.error());
  }

  listArea_ = geometry->visible && geometry->geometry.valid
                ? geometry->geometry.surface.intersection(geometry->geometry.clip)
                : portals::CellRect{};

  return app.tree().edit(rows_.node(), [&](BookmarkRows &view) {
    view.prepare(geometry->geometry, app.widthPolicy());
  });
}

std::expected<void, portals::TreeError> BookmarkDialogController::completedLayout(portals::Application &) {
  if (!focus_ || !opened()) {
    return {};
  }

  const auto result = *focus_ == Focus::NAME            ? name_.focus()
                      : *focus_ == Focus::DELETE_BUTTON ? confirm_.focus()
                                                        : rows_.focus();

  if (!result) {
    return std::unexpected(portals::TreeError::CALLBACK_FAILED);
  }

  focus_.reset();

  return {};
}

void BookmarkDialogController::checkpoint() {
  if (state_->editing && name_.node() != portals::Node<portals::LineEdit>{}) {
    state_->draft = checked(name_.text().get(), "Could not retain bookmark edit across resize.");
  }

  state_->visible = state_->visible || opened();
  retiring_ = true;
}

void BookmarkDialogController::close() {
  checked(dialog_.dismiss().result(), "Could not close bookmarks.");
}

BookmarkId BookmarkDialogController::selectedId() const {
  return state_->selected < state_->entries.size() ? state_->entries[state_->selected].id : 0;
}

void BookmarkDialogController::reload(std::optional<BookmarkId> select) {
  auto entries = callbacks_.load();
  auto selected = std::min(state_->selected, entries.empty() ? 0 : entries.size() - 1);

  if (select) {
    const auto found = std::ranges::find(entries, *select, &Bookmark::id);

    if (found != entries.end()) {
      selected = static_cast<std::size_t>(found - entries.begin());
    }
  }

  listArea_ = {};
  state_->entries = std::move(entries);
  state_->selected = selected;
  state_->first = std::min(state_->first, selected);
  dirty_ = true;
}

void BookmarkDialogController::add() {
  try {
    const auto id = callbacks_.add();

    reload(id);
    beginRename();
  } catch (const std::exception &error) {
    fail(error);
  }
}

void BookmarkDialogController::activate() {
  const auto id = selectedId();

  if (!id) {
    return;
  }

  try {
    callbacks_.jump(id);
    close();
  } catch (const std::exception &error) {
    fail(error);
  }
}

void BookmarkDialogController::beginRename() {
  if (!selectedId()) {
    return;
  }

  listArea_ = {};
  state_->editingId = selectedId();
  state_->draft = sanitizeText(state_->entries[state_->selected].title);
  state_->editing = true;
  state_->confirmingDelete = false;
  state_->error.clear();
  resetName_ = true;
  focus_ = Focus::NAME;
}

void BookmarkDialogController::rename() {
  if (!state_->editing || !state_->editingId) {
    return;
  }

  try {
    state_->draft = checked(name_.text().get(), "Could not read the bookmark name.");
    callbacks_.rename(state_->editingId, state_->draft);

    const auto id = state_->editingId;

    cancelEdit();
    reload(id);
  } catch (const std::exception &error) {
    fail(error);
  }
}

void BookmarkDialogController::beginDelete() {
  if (!selectedId()) {
    return;
  }

  listArea_ = {};
  state_->deletingId = selectedId();
  state_->confirmingDelete = true;
  state_->editing = false;
  state_->error.clear();
  focus_ = Focus::DELETE_BUTTON;
}

void BookmarkDialogController::erase() {
  if (!state_->confirmingDelete || !state_->deletingId) {
    return;
  }

  try {
    callbacks_.erase(state_->deletingId);
    cancelEdit();
    reload();
  } catch (const std::exception &error) {
    fail(error);
  }
}

void BookmarkDialogController::cancelEdit() {
  listArea_ = {};
  state_->editing = state_->confirmingDelete = false;
  state_->editingId = state_->deletingId = 0;
  state_->draft.clear();
  state_->error.clear();
  resetName_ = false;
  focus_ = Focus::LIST;
}

void BookmarkDialogController::move(long long amount) {
  const auto last = state_->entries.empty() ? 0 : static_cast<long long>(state_->entries.size() - 1);

  state_->selected = static_cast<std::size_t>(std::clamp(static_cast<long long>(state_->selected) + amount, 0LL, last));
  dirty_ = true;
}

void BookmarkDialogController::fail(const std::exception &error) {
  listArea_ = {};

  try {
    state_->error = sanitizeText(error.what());
  } catch (const ReaderError &) {
    state_->error = "Bookmark operation failed.";
  }
}
} // namespace reader
