#include "reader/terminal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace reader {
namespace {
using portals::TerminalError;
using portals::TerminalErrorKind;
using portals::TerminalStatus;
constexpr std::string_view BEGIN_UPDATE = "\x1b[?2026h";
constexpr std::string_view END_UPDATE = "\x1b[?2026l";
constexpr std::string_view CLOSE_RESET = "\x18\x1b[?2026l";
constexpr std::string_view BASELINE = "\x18\x1b[0m\x1b[?6l\x1b[r\x1b[4l\x1b[?7l";
constexpr std::string_view FINISH = "\x1b[0m\x1b[1;1H\x1b[?7h";
constexpr auto CLOSE_DRAIN = std::chrono::milliseconds{250};

// Measuring and writing follow exactly the same bounded path.
class Batch {
public:
  explicit Batch(std::size_t limit, std::string *output = nullptr) : limit_(limit), output_(output) {}

  void append(std::string_view bytes) {
    if (bytes.size() > limit_ - size_) {
      throw TerminalError{TerminalErrorKind::OUTPUT_LIMIT};
    }

    size_ += bytes.size();

    if (output_) {
      output_->append(bytes);
    }
  }

  void number(std::uint32_t value) {
    std::array<char, 11> digits{};
    const auto converted = std::to_chars(digits.data(), digits.data() + digits.size(), value);

    append({digits.data(), static_cast<std::size_t>(converted.ptr - digits.data())});
  }

  std::size_t size() const noexcept { return size_; }

private:
  std::size_t limit_;
  std::size_t size_{};
  std::string *output_;
};

void cursor(Batch &batch, portals::CellPoint point) {
  batch.append("\x1b[");
  batch.number(static_cast<std::uint32_t>(point.y) + 1);
  batch.append(";");
  batch.number(static_cast<std::uint32_t>(point.x) + 1);
  batch.append("H");
}

void background(Batch &batch, const portals::CellStyle &style) {
  batch.append("\x1b[0");

  if (style.background) {
    batch.append(";48;2;");
    batch.number(style.background->red);
    batch.append(";");
    batch.number(style.background->green);
    batch.append(";");
    batch.number(style.background->blue);
  }

  batch.append("m");
}

bool validPayload(const std::shared_ptr<const std::string> &payload) {
  if (!payload || !payload->starts_with("\x1bP") || !payload->ends_with("\x1b\\")) {
    return false;
  }

  const auto body = std::string_view(*payload).substr(2, payload->size() - 4);
  const auto q = body.find('q');

  if (q == std::string_view::npos ||
      !std::all_of(body.begin(), body.begin() + static_cast<std::ptrdiff_t>(q),
                   [](char c) { return (c >= '0' && c <= '9') || c == ';'; })) {
    return false;
  }

  return std::all_of(body.begin(), body.end(), [](unsigned char c) { return c >= 0x20 && c <= 0x7e; });
}

bool validFrame(const RasterFrame *frame, const MixedLimits &limits) {
  if (!frame) {
    return true;
  }

  if (frame->images.size() > limits.maxImageTiles || frame->viewport.width < 0 ||
      frame->viewport.height < 0 ||
      (!frame->images.empty() && (frame->viewport.width == 0 || frame->viewport.height == 0))) {
    return false;
  }

  const auto bounds = portals::CellRect::from({}, frame->viewport);

  if (!bounds) {
    return false;
  }

  for (std::size_t i = 0; i < frame->images.size(); ++i) {
    const auto &image = frame->images[i];

    if (image.cells.empty() || !bounds->contains(image.cells) ||
        (!image.opaqueCells.empty() && !image.cells.contains(image.opaqueCells)) ||
        !validPayload(image.payload)) {
      return false;
    }

    for (std::size_t j = 0; j < i; ++j) {
      if (!image.cells.intersection(frame->images[j].cells).empty()) {
        return false;
      }
    }
  }

  return true;
}

void clearRun(Batch &batch, int x, int row, int width) {
  if (width == 0) {
    return;
  }

  cursor(batch, {x, row});
  batch.append("\x1b[");
  batch.number(static_cast<std::uint32_t>(width));
  batch.append("X");
}

void clearExposed(Batch &batch, const RasterFrame &old, const RasterFrame *next, portals::CellRect bounds) {
  std::vector<std::pair<int, int>> covered;

  if (next) {
    covered.reserve(next->images.size());
  }

  for (const auto &image : old.images) {
    const auto rect = image.cells.intersection(bounds);

    if (rect.empty()) {
      continue;
    }

    for (auto row = rect.origin().y; row < rect.bottom(); ++row) {
      covered.clear();

      if (next) {
        for (const auto &replacement : next->images) {
          const auto opaque = replacement.opaqueCells.intersection(rect);

          if (!opaque.empty() && row >= opaque.origin().y && row < opaque.bottom()) {
            covered.emplace_back(opaque.origin().x, opaque.right());
          }
        }
      }

      std::sort(covered.begin(), covered.end());

      auto exposed = rect.origin().x;

      // Only proven opaque pixels can preserve old cells until the new DCS.
      // Transparent SIXEL edge cells must still be erased before revealed text.
      for (const auto &[begin, end] : covered) {
        clearRun(batch, exposed, row, begin - exposed);
        exposed = end;
      }

      clearRun(batch, exposed, row, rect.right() - exposed);
    }
  }
}

std::size_t encode(Batch &batch, const RasterFrame *old, const RasterFrame *next, portals::CellSize viewport,
                   std::string_view cells) {
  batch.append(BEGIN_UPDATE);
  batch.append(BASELINE);

  if (old) {
    background(batch, next ? next->background : old->background);
    clearExposed(batch, *old, next, *portals::CellRect::from({}, viewport));
  }

  const auto prefix = batch.size();

  batch.append(cells);
  // Portals cell output restores wrap; establish placement modes after it.
  batch.append(BASELINE);
  batch.append("\x1b[?80l");

  if (next) {
    for (const auto &image : next->images) {
      cursor(batch, image.cells.origin());
      batch.append(*image.payload);
    }
  }

  batch.append(FINISH);
  batch.append(END_UPDATE);

  return prefix;
}
} // namespace

struct MixedTerminal::State {
  struct Pending {
    std::size_t total{};
    std::size_t prefix{};
    std::size_t logical{};
    std::size_t actualDone{};
    std::size_t logicalDone{};
    std::shared_ptr<const RasterFrame> old;
    std::shared_ptr<const RasterFrame> next;
  };

  std::unique_ptr<portals::ApplicationTerminal> delegate;
  PixelSize cell;
  MixedLimits limits;
  std::shared_ptr<const RasterFrame> desired;
  std::shared_ptr<const RasterFrame> committed;
  std::optional<Pending> pending;
  std::optional<TerminalError> failure;
  bool closed{};
};

MixedTerminal::MixedTerminal(std::unique_ptr<portals::ApplicationTerminal> delegate, PixelSize cell,
                             MixedLimits limits)
    : state_(std::make_unique<State>()) {
  if (!delegate || cell.width <= 0 || cell.height <= 0 || limits.maxFrameBytes == 0 ||
      limits.maxImageTiles == 0) {
    throw std::invalid_argument("Invalid mixed terminal options");
  }

  state_->delegate = std::move(delegate);
  state_->cell = cell;
  state_->limits = limits;
}

MixedTerminal::~MixedTerminal() { (void)close(); }

void MixedTerminal::setRasterFrame(std::shared_ptr<const RasterFrame> frame) noexcept {
  state_->desired = std::move(frame);
}

PixelSize MixedTerminal::cellSize() const noexcept { return state_->cell; }

std::expected<void, TerminalError> MixedTerminal::submit(std::string bytes) {
  auto &s = *state_;

  if (s.closed) {
    return std::unexpected(TerminalError{TerminalErrorKind::CLOSED});
  }

  if (s.failure) {
    return std::unexpected(*s.failure);
  }

  if (s.pending) {
    return std::unexpected(TerminalError{TerminalErrorKind::OUTPUT_PENDING});
  }

  // Empty cell diffs cannot carry an image-only commit. The UI invalidates a
  // visible cell whenever its raster generation changes.
  if (bytes.empty()) {
    return {};
  }

  const auto viewport = s.delegate->size();

  if (!viewport) {
    return std::unexpected(viewport.error());
  }

  if (viewport->width < 0 || viewport->height < 0 || !validFrame(s.desired.get(), s.limits)) {
    return std::unexpected(TerminalError{TerminalErrorKind::INVALID_OPTIONS});
  }

  try {
    auto actual = s.desired;

    if (actual && actual->viewport != *viewport) {
      // Resize can overtake a prepared frame before FrameWriter submits it.
      // A SIXEL payload cannot be cropped safely here. Send the original cell
      // transaction without graphics, then let the next preparation repaint.
      auto empty = std::make_shared<RasterFrame>();

      empty->viewport = *viewport;
      empty->background = actual->background;
      empty->revision = actual->revision;
      actual = std::move(empty);
    }

    Batch measure(s.limits.maxFrameBytes);
    const auto prefix = encode(measure, s.committed.get(), actual.get(), *viewport, bytes);
    std::string batch;

    batch.reserve(measure.size());

    Batch output(s.limits.maxFrameBytes, &batch);

    (void)encode(output, s.committed.get(), actual.get(), *viewport, bytes);

    State::Pending pending{batch.size(), prefix, bytes.size(), 0, 0, s.committed, std::move(actual)};
    std::expected<void, TerminalError> accepted;

    try {
      accepted = s.delegate->submit(std::move(batch));
    } catch (...) {
      s.failure = TerminalError{TerminalErrorKind::OUTPUT_UNCERTAIN};
      s.committed.reset();

      throw;
    }

    if (!accepted) {
      return accepted;
    }

    s.pending = std::move(pending);

    return {};
  } catch (const TerminalError &error) {
    return std::unexpected(error);
  }
}

portals::TerminalWrite MixedTerminal::flush(portals::TerminalDeadline deadline, std::stop_token stop) {
  auto &s = *state_;

  if (s.closed || s.failure) {
    return {TerminalStatus::FAILED, 0, s.pending ? s.pending->logical - s.pending->logicalDone : 0,
            s.failure.value_or(TerminalError{TerminalErrorKind::CLOSED})};
  }

  portals::TerminalWrite result;

  try {
    result = s.delegate->flush(deadline, stop);
  } catch (...) {
    s.failure = TerminalError{TerminalErrorKind::OUTPUT_UNCERTAIN};
    s.committed.reset();

    throw;
  }

  if (!s.pending) {
    if (result.completed != 0 || result.pending != 0 || result.error ||
        (result.status != TerminalStatus::PROGRESS && result.status != TerminalStatus::DEADLINE &&
         result.status != TerminalStatus::STOPPED)) {
      s.failure = result.error.value_or(TerminalError{TerminalErrorKind::OUTPUT_UNCERTAIN});

      return {TerminalStatus::FAILED, 0, 0, s.failure};
    }

    return result;
  }

  auto &pending = *s.pending;
  const auto remaining = pending.total - pending.actualDone;
  const bool knownStatus = result.status == TerminalStatus::PROGRESS ||
                           result.status == TerminalStatus::DEADLINE ||
                           result.status == TerminalStatus::STOPPED;
  const bool consistent = result.completed <= remaining && result.pending == remaining - result.completed;

  if (result.error || !knownStatus || !consistent ||
      (result.status == TerminalStatus::PROGRESS && result.pending != 0)) {
    s.failure = result.error.value_or(TerminalError{TerminalErrorKind::OUTPUT_UNCERTAIN});
    s.committed.reset();

    return {TerminalStatus::FAILED, 0, pending.logical - pending.logicalDone, s.failure};
  }

  pending.actualDone += result.completed;

  // One logical byte remains withheld through every graphics/reset byte. A
  // FrameWriter can therefore never publish its cell frame during a partial DCS.
  const auto bodyDone = pending.actualDone > pending.prefix ? pending.actualDone - pending.prefix : 0;
  const bool complete = result.status == TerminalStatus::PROGRESS && result.pending == 0;
  const auto logicalDone = complete ? pending.logical : std::min(bodyDone, pending.logical - 1);
  const auto delta = logicalDone - pending.logicalDone;

  pending.logicalDone = logicalDone;
  result.completed = delta;
  result.pending = pending.logical - logicalDone;

  if (complete) {
    s.committed = std::move(pending.next);
    s.pending.reset();
  }

  return result;
}

portals::TerminalRead MixedTerminal::read(portals::TerminalDeadline deadline, std::stop_token stop) {
  return state_->delegate->read(deadline, stop);
}

std::expected<portals::CellSize, TerminalError> MixedTerminal::size() const {
  return state_->delegate->size();
}

std::expected<void, TerminalError> MixedTerminal::close() noexcept {
  auto &s = *state_;

  if (s.closed) {
    return {};
  }

  std::optional<TerminalError> failure = s.failure;

  if (s.pending && !failure) {
    try {
      const auto result = flush(std::chrono::steady_clock::now() + CLOSE_DRAIN, {});

      if (result.error || result.pending != 0) {
        failure = result.error.value_or(TerminalError{TerminalErrorKind::OUTPUT_UNCERTAIN});
      }
    } catch (...) {
      failure = TerminalError{TerminalErrorKind::OUTPUT_UNCERTAIN};
    }
  }

  if (!s.pending && !failure) {
    try {
      const auto accepted = s.delegate->submit(std::string(CLOSE_RESET));

      if (!accepted) {
        failure = accepted.error();
      } else {
        const auto result = s.delegate->flush(std::chrono::steady_clock::now() + CLOSE_DRAIN, {});

        if (result.error || result.status != TerminalStatus::PROGRESS || result.pending != 0 ||
            result.completed != CLOSE_RESET.size()) {
          failure = result.error.value_or(TerminalError{TerminalErrorKind::OUTPUT_UNCERTAIN});
        }
      }
    } catch (...) {
      failure = TerminalError{TerminalErrorKind::OUTPUT_UNCERTAIN};
    }
  }

  // The exclusive native owner joins uncertain output and sends CAN before
  // restoring the screen. It has no synchronized-output reset hook, so an
  // uncertain close relies on Windows Terminal's automatic synchronization
  // timeout; its current renderer uses 100 ms, not a physical display deadline.
  // Never race that owner with a second raw writer or replay unknown bytes.
  const auto closed = s.delegate->close();

  s.closed = true;
  s.pending.reset();
  s.committed.reset();
  s.desired.reset();

  if (!closed) {
    if (!failure) {
      return closed;
    }

    failure->restoration_code = closed.error().native_code;
  }

  return failure ? std::expected<void, TerminalError>{std::unexpected(*failure)}
                 : std::expected<void, TerminalError>{};
}

portals::PointerCaptureCapabilities MixedTerminal::pointerCaptureCapabilities() const noexcept {
  return state_->delegate->pointerCaptureCapabilities();
}

bool MixedTerminal::terminalReports() const noexcept { return state_->delegate->terminalReports(); }

std::expected<void, TerminalError> MixedTerminal::protocol(const portals::InputProtocolEvent &report) {
  return state_->delegate->protocol(report);
}

std::expected<void, TerminalError> MixedTerminal::pointerMetrics(bool usable) {
  return state_->delegate->pointerMetrics(usable);
}

#ifdef _WIN32
namespace {
constexpr auto QUERY_BUDGET = std::chrono::milliseconds{1000};
constexpr std::size_t MAX_QUERY_RECORDS = 4096;
constexpr std::size_t MAX_REPLY_CHARS = 32;
constexpr int MAX_CELL_UNITS = 4096;

void nativeCheck(BOOL result, std::string_view operation) {
  if (!result) {
    throw ReaderError(ErrorCode::IO_ERROR,
                      std::string(operation) + " failed (Win32 " + std::to_string(GetLastError()) + ")");
  }
}

} // namespace

namespace detail {
// Internal testable helper. Only the calling preflight thread performs output;
// its watchdog cancels that thread's synchronous operation after the deadline.
void writePreflight(HANDLE output, std::string_view bytes, std::chrono::milliseconds budget) {
  struct Watchdog {
    HANDLE owner;
    HANDLE finished;
    DWORD budget;
  };

  const auto owner = OpenThread(THREAD_TERMINATE, FALSE, GetCurrentThreadId());

  nativeCheck(owner != nullptr, "OpenThread(preflight)");

  const auto finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);

  if (!finished) {
    CloseHandle(owner);
    nativeCheck(FALSE, "CreateEventW(preflight)");
  }

  Watchdog context{owner, finished, static_cast<DWORD>(budget.count())};
  const auto monitor = CreateThread(
    nullptr, 0,
    [](void *value) -> DWORD {
      const auto &watchdog = *static_cast<const Watchdog *>(value);

      if (WaitForSingleObject(watchdog.finished, watchdog.budget) == WAIT_TIMEOUT) {
        // Cancellation can race issuance of the synchronous write. Keep cancelling
        // until the owner acknowledges completion, rather than missing that race.
        do {
          CancelSynchronousIo(watchdog.owner);
        } while (WaitForSingleObject(watchdog.finished, 10) == WAIT_TIMEOUT);
      }

      return 0;
    },
    &context, 0, nullptr);

  if (!monitor) {
    CloseHandle(finished);
    CloseHandle(owner);
    nativeCheck(FALSE, "CreateThread(preflight watchdog)");
  }

  DWORD written{};
  const auto success = WriteFile(output, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
  const auto error = success ? ERROR_SUCCESS : GetLastError();

  SetEvent(finished);
  WaitForSingleObject(monitor, INFINITE);
  CloseHandle(monitor);
  CloseHandle(finished);
  CloseHandle(owner);

  if (!success || written != bytes.size()) {
    throw ReaderError(ErrorCode::IO_ERROR,
                      "Terminal geometry query write failed (Win32 " + std::to_string(error) + ")");
  }
}
} // namespace detail

namespace {
// This guard exists only before the Portals owner is opened. It restores all
// input records except the correlated geometry reply, including on failure.
class GeometryProbe {
public:
  GeometryProbe(HANDLE input, HANDLE output) : input_(input), output_(output) {
    nativeCheck(GetConsoleMode(input_, &inputMode_), "GetConsoleMode(input)");
    nativeCheck(GetConsoleMode(output_, &outputMode_), "GetConsoleMode(output)");
    outputCp_ = GetConsoleOutputCP();
    inputCp_ = GetConsoleCP();

    if (outputCp_ == 0 || inputCp_ == 0) {
      throw ReaderError(ErrorCode::IO_ERROR, "Console code pages are unavailable");
    }

    retained_.reserve(MAX_QUERY_RECORDS);
    candidate_.reserve(MAX_QUERY_RECORDS);
    reply_.reserve(MAX_REPLY_CHARS + 1);
  }

  ~GeometryProbe() { (void)restore(); }

  PixelSize query() {
    changed_ = true;
    nativeCheck(SetConsoleMode(input_, (inputMode_ & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT |
                                                       ENABLE_PROCESSED_INPUT | ENABLE_QUICK_EDIT_MODE)) |
                                         ENABLE_EXTENDED_FLAGS | ENABLE_VIRTUAL_TERMINAL_INPUT),
                "SetConsoleMode(input)");
    nativeCheck(
      SetConsoleMode(output_, outputMode_ | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING),
      "SetConsoleMode(output)");
    nativeCheck(SetConsoleOutputCP(CP_UTF8), "SetConsoleOutputCP");

    // Preserve queued user input before issuing the query: an old typed reply
    // cannot accidentally become this query's geometry.
    DWORD available{};

    nativeCheck(GetNumberOfConsoleInputEvents(input_, &available), "GetNumberOfConsoleInputEvents");

    if (available > MAX_QUERY_RECORDS - MAX_REPLY_CHARS) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Too much queued input for terminal geometry query");
    }

    while (available-- > 0) {
      retained_.push_back(readRecord());
    }

    constexpr std::string_view query = "\x1b[16t";
    detail::writePreflight(output_, query, QUERY_BUDGET);

    const auto deadline = std::chrono::steady_clock::now() + QUERY_BUDGET;

    while (std::chrono::steady_clock::now() < deadline &&
           retained_.size() + candidate_.size() < MAX_QUERY_RECORDS) {
      const auto waited = WaitForSingleObject(input_, 10);

      if (waited == WAIT_TIMEOUT) {
        continue;
      }

      if (waited != WAIT_OBJECT_0) {
        throw ReaderError(ErrorCode::IO_ERROR, "Waiting for terminal geometry failed");
      }

      const auto record = readRecord();

      if (auto result = consume(record)) {
        const auto restored = restore();

        nativeCheck(restored, "Restore terminal geometry probe");

        return *result;
      }
    }

    throw ReaderError(ErrorCode::IO_ERROR,
                      "Terminal did not report CSI16t graphic cell geometry; use --cell WIDTHxHEIGHT");
  }

private:
  INPUT_RECORD readRecord() {
    INPUT_RECORD record{};
    DWORD count{};

    nativeCheck(ReadConsoleInputW(input_, &record, 1, &count), "ReadConsoleInputW");

    if (count != 1) {
      throw ReaderError(ErrorCode::IO_ERROR, "Incomplete console input record");
    }

    return record;
  }

  void retainCandidate() {
    retained_.insert(retained_.end(), candidate_.begin(), candidate_.end());
    candidate_.clear();
    reply_.clear();
  }

  std::optional<PixelSize> consume(const INPUT_RECORD &record) {
    if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown ||
        record.Event.KeyEvent.wRepeatCount != 1) {
      // Non-character records do not split a fragmented query response.
      (candidate_.empty() ? retained_ : candidate_).push_back(record);

      return {};
    }

    const auto c = record.Event.KeyEvent.uChar.UnicodeChar;

    if (reply_.empty() && c != L'\x1b') {
      retained_.push_back(record);

      return {};
    }

    candidate_.push_back(record);
    reply_.push_back(c);

    constexpr std::wstring_view prefix = L"\x1b[6;";
    bool valid = reply_.size() <= MAX_REPLY_CHARS;

    if (reply_.size() <= prefix.size()) {
      valid = prefix.starts_with(reply_);
    } else {
      valid = (c >= L'0' && c <= L'9') || c == L';' || c == L't';
    }

    if (!valid) {
      retainCandidate();

      return {};
    }

    if (c != L't') {
      return {};
    }

    const auto body = std::wstring_view(reply_).substr(prefix.size(), reply_.size() - prefix.size() - 1);
    const auto separator = body.find(L';');
    int height{}, width{};
    const auto parse = [](std::wstring_view value, int &number) {
      if (value.empty() || value.size() > 4) {
        return false;
      }

      for (const auto digit : value) {
        if (digit < L'0' || digit > L'9') {
          return false;
        }

        number = number * 10 + digit - L'0';
      }

      return number > 0 && number <= MAX_CELL_UNITS;
    };

    if (separator == std::wstring_view::npos || !parse(body.substr(0, separator), height) ||
        !parse(body.substr(separator + 1), width)) {
      retainCandidate();

      return {};
    }

    for (const auto &saved : candidate_) {
      if (saved.EventType != KEY_EVENT || !saved.Event.KeyEvent.bKeyDown ||
          saved.Event.KeyEvent.wRepeatCount != 1) {
        retained_.push_back(saved);
      }
    }

    candidate_.clear();
    reply_.clear();

    return PixelSize{width, height};
  }

  BOOL restore() noexcept {
    if (!changed_) {
      return TRUE;
    }

    // Capacity was reserved before changing console state. No allocation is
    // needed to preserve an incomplete candidate during stack unwinding.
    retainCandidate();

    BOOL success = TRUE;
    DWORD offset{};

    while (offset < retained_.size()) {
      DWORD written{};

      if (!WriteConsoleInputW(input_, retained_.data() + offset,
                              static_cast<DWORD>(retained_.size() - offset), &written) ||
          written == 0) {
        success = FALSE;

        break;
      }

      offset += written;
    }

    retained_.erase(retained_.begin(), retained_.begin() + offset);

    if (!SetConsoleMode(input_, inputMode_))
      success = FALSE;
    if (!SetConsoleMode(output_, outputMode_))
      success = FALSE;
    if (!SetConsoleOutputCP(outputCp_))
      success = FALSE;
    if (!SetConsoleCP(inputCp_))
      success = FALSE;

    if (success) {
      changed_ = false;
    }

    return success;
  }

  HANDLE input_;
  HANDLE output_;
  DWORD inputMode_{}, outputMode_{};
  UINT inputCp_{}, outputCp_{};
  bool changed_{};
  std::vector<INPUT_RECORD> retained_;
  std::vector<INPUT_RECORD> candidate_;
  std::wstring reply_;
};
} // namespace
#endif

std::unique_ptr<MixedTerminal> openReaderTerminal(const ReaderTerminalOptions &options) {
  if (options.mixed.maxFrameBytes == 0 || options.mixed.maxImageTiles == 0 ||
      (options.cell && (options.cell->width <= 0 || options.cell->height <= 0))) {
    throw ReaderError(ErrorCode::IO_ERROR, "Graphic cell override must be positive");
  }

#ifdef _WIN32
  const auto input = GetStdHandle(STD_INPUT_HANDLE);
  const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
  PixelSize cell;

  if (options.cell) {
    cell = *options.cell;
  } else {
    GeometryProbe probe(input, output);

    cell = probe.query();
  }

  portals::TerminalOptions nativeOptions;

  nativeOptions.max_output_bytes = options.mixed.maxFrameBytes;

  auto terminal = portals::openNativeApplicationTerminal(
    {reinterpret_cast<std::intptr_t>(input), reinterpret_cast<std::intptr_t>(output)}, nativeOptions,
    std::chrono::milliseconds{2000}, true, portals::NativeScreenMode::ALTERNATE_SCREEN);

  if (!terminal) {
    throw ReaderError(ErrorCode::IO_ERROR, "Could not open native Portals terminal (kind " +
                                             std::to_string(static_cast<int>(terminal.error().kind)) +
                                             ", Win32 " + std::to_string(terminal.error().native_code) + ")");
  }

  return std::make_unique<MixedTerminal>(std::move(*terminal), cell, options.mixed);
#else
  throw ReaderError(ErrorCode::IO_ERROR, "Reader native terminal is currently supported on Windows only");
#endif
}
} // namespace reader
