// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/terminal.hpp"
#include <algorithm>
#include <chrono>
#include <deque>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>

namespace reader::detail {
void writePreflight(HANDLE output, std::string_view bytes, std::chrono::milliseconds budget);
}
#endif

namespace {
using portals::TerminalError;
using portals::TerminalErrorKind;
using portals::TerminalStatus;

void check(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}

class FakeTerminal final : public portals::ApplicationTerminal {
public:
  std::string batch;
  std::string wire;
  std::size_t offset{};
  int submissions{};
  int closes{};
  int reads{};
  int protocols{};
  int metrics{};
  bool reject{};
  bool holdLast{};
  portals::CellSize viewport{80, 25};
  std::deque<portals::TerminalWrite> results;

  std::expected<void, TerminalError> submit(std::string bytes) override {
    ++submissions;
    if (reject)
      return std::unexpected(TerminalError{TerminalErrorKind::OUTPUT_LIMIT});
    batch = std::move(bytes);
    offset = 0;

    return {};
  }

  portals::TerminalWrite flush(portals::TerminalDeadline, std::stop_token) override {
    portals::TerminalWrite result{TerminalStatus::PROGRESS, batch.size() - offset, 0, {}};
    if (holdLast && result.completed > 1) {
      --result.completed;
      result.pending = 1;
      result.status = TerminalStatus::DEADLINE;
    }

    if (!results.empty()) {
      result = results.front();
      results.pop_front();
    }
    const auto count = std::min(result.completed, batch.size() - offset);

    wire.append(batch, offset, count);
    offset += count;

    return result;
  }

  portals::TerminalRead read(portals::TerminalDeadline, std::stop_token) override {
    ++reads;

    return {TerminalStatus::STOPPED};
  }

  std::expected<portals::CellSize, TerminalError> size() const override {
    return viewport;
  }

  std::expected<void, TerminalError> close() noexcept override {
    ++closes;

    return {};
  }

  bool terminalReports() const noexcept override {
    return true;
  }

  std::expected<void, TerminalError> protocol(const portals::InputProtocolEvent &) override {
    ++protocols;

    return {};
  }

  std::expected<void, TerminalError> pointerMetrics(bool) override {
    ++metrics;

    return {};
  }
};

struct Fixture {
  FakeTerminal *fake{};
  reader::MixedTerminal terminal;

  explicit Fixture(reader::MixedLimits limits = {}) : terminal(makeFake(), {10, 20}, limits) {
  }

  std::unique_ptr<FakeTerminal> makeFake() {
    auto result = std::make_unique<FakeTerminal>();

    fake = result.get();

    return result;
  }

  portals::TerminalWrite flush() {
    return terminal.flush(std::chrono::steady_clock::now() + std::chrono::seconds{1}, {});
  }
};

std::shared_ptr<reader::RasterFrame> frame(int x = 3, int y = 4) {
  auto result = std::make_shared<reader::RasterFrame>();

  result->viewport = {80, 25};
  result->images.push_back({*portals::CellRect::from({x, y}, {2, 2}),
                            std::make_shared<const std::string>("\x1bP0;1q\"1;1;20;40#0;2;0;0;0!20~-\x1b\\")});

  return result;
}

struct Clear {
  int x{}, y{}, width{};
  bool operator==(const Clear &) const = default;
};

std::vector<Clear> clears(std::string_view bytes) {
  std::vector<Clear> result;
  int x{}, y{};

  for (std::size_t i = 0; i + 2 < bytes.size(); ++i) {
    if (bytes.substr(i, 2) != "\x1b[") {
      continue;
    }

    const auto start = i + 2;
    auto end = start;

    while (end < bytes.size() && ((bytes[end] >= '0' && bytes[end] <= '9') || bytes[end] == ';')) {
      ++end;
    }

    if (end == start || end == bytes.size()) {
      continue;
    }

    const std::string parameters(bytes.substr(start, end - start));
    const auto separator = parameters.find(';');

    if (bytes[end] == 'H' && separator != std::string::npos) {
      y = std::stoi(parameters.substr(0, separator)) - 1;
      x = std::stoi(parameters.substr(separator + 1)) - 1;
    } else if (bytes[end] == 'X' && separator == std::string::npos) {
      result.push_back({x, y, std::stoi(parameters)});
    }
  }

  return result;
}

std::shared_ptr<reader::RasterFrame> tiles(std::initializer_list<portals::CellRect> rectangles) {
  auto result = std::make_shared<reader::RasterFrame>();

  result->viewport = {80, 25};

  for (const auto rect : rectangles) {
    result->images.push_back({rect, frame()->images.front().payload, rect});
  }

  return result;
}

portals::CellRect rect(int x, int y, int width, int height) {
  return *portals::CellRect::from({x, y}, {width, height});
}

void exposedRasterClears() {
  const auto oldRect = rect(2, 3, 6, 4);

  bool allPassed = true;

  const auto run = [&](const char *name, std::shared_ptr<reader::RasterFrame> old,
                       std::shared_ptr<reader::RasterFrame> next, std::vector<Clear> expected) {
    Fixture f;

    f.terminal.setRasterFrame(old);
    check(f.terminal.submit("OLD").has_value() && f.flush().pending == 0, "clear scenario setup failed");
    f.terminal.setRasterFrame(next);
    check(f.terminal.submit("CELLS").has_value(), "clear scenario submit failed");

    const auto actual = clears(f.fake->batch);
    std::size_t clearCells{};

    for (const auto &clear : actual) {
      clearCells += clear.width;
    }

    std::cout << "clear " << name << ": " << clearCells << " cells, " << actual.size() << " runs\n";
    allPassed &= actual == expected;

    const auto body = f.fake->batch.find("CELLS");

    for (const auto &clear : actual) {
      const auto command = "\x1b[" + std::to_string(clear.y + 1) + ";" + std::to_string(clear.x + 1) + "H\x1b[" +
                           std::to_string(clear.width) + "X";

      check(f.fake->batch.find(command) < body, "clear overwrote newly revealed logical cells");
    }

    check(f.fake->batch.find("\x1bP") == std::string::npos || f.fake->batch.find("\x1bP") > body,
          "new DCS preceded logical cells");
    check(f.flush().pending == 0, "clear scenario did not commit");
  };

  run("unchanged", tiles({oldRect}), tiles({oldRect}), {});
  run("scroll-one-row", tiles({oldRect}), tiles({rect(2, 4, 6, 4)}), {{2, 3, 6}});
  run("moved-tile", tiles({oldRect}), tiles({rect(4, 4, 6, 4)}), {{2, 3, 6}, {2, 4, 2}, {2, 5, 2}, {2, 6, 2}});
  run("two-opaque-tiles", tiles({rect(2, 3, 8, 2)}), tiles({rect(7, 3, 3, 2), rect(2, 3, 3, 2)}),
      {{5, 3, 2}, {5, 4, 2}});

  auto partial = tiles({oldRect});

  partial->images.front().opaqueCells = rect(2, 3, 5, 3);
  run("partial-edge", tiles({oldRect}), partial, {{7, 3, 1}, {7, 4, 1}, {7, 5, 1}, {2, 6, 6}});

  auto unknown = tiles({oldRect});

  unknown->images.front().opaqueCells = {};
  run("unknown-opacity", tiles({oldRect}), unknown, {{2, 3, 6}, {2, 4, 6}, {2, 5, 6}, {2, 6, 6}});
  run("right-image-removed", tiles({oldRect, rect(12, 3, 3, 2)}), tiles({oldRect}), {{12, 3, 3}, {12, 4, 3}});
  check(allPassed, "old raster clearing included fully opaque replacement cells");

  Fixture resized;

  resized.terminal.setRasterFrame(tiles({rect(2, 3, 8, 2)}));
  check(resized.terminal.submit("OLD").has_value() && resized.flush().pending == 0, "clamped coverage setup failed");
  resized.fake->viewport = {7, 4};

  auto clipped = tiles({rect(4, 3, 3, 1)});

  clipped->viewport = resized.fake->viewport;
  resized.terminal.setRasterFrame(clipped);
  check(resized.terminal.submit("NEW").has_value(), "clamped coverage submit failed");
  check(clears(resized.fake->batch) == std::vector<Clear>{{2, 3, 2}},
        "old clear was not clamped or included opaque cells after resize");
  check(resized.flush().pending == 0, "clamped coverage did not commit");
}

void synchronizedBatch() {
  Fixture f;

  f.terminal.setRasterFrame(frame());
  check(f.terminal.submit("CELL").has_value(), "synchronized submit failed");
  check(f.fake->batch.starts_with("\x1b[?2026h"), "batch did not begin synchronized output");
  check(f.fake->batch.ends_with("\x1b[?2026l"), "batch did not end synchronized output");

  const auto total = f.fake->batch.size();
  const auto prefix = f.fake->batch.find("CELL");

  f.fake->results = {{TerminalStatus::DEADLINE, prefix, total - prefix, {}},
                     {TerminalStatus::DEADLINE, total - prefix - 1, 1, {}},
                     {TerminalStatus::PROGRESS, 1, 0, {}}};
  check(f.flush().completed == 0, "synchronized prefix credited as logical cells");

  const auto partial = f.flush();

  check(partial.completed == 3 && partial.pending == 1 && f.fake->wire.back() == '6',
        "logical frame committed before final synchronized reset byte");
  check(f.flush().completed == 1 && f.fake->wire.ends_with("\x1b[?2026l"),
        "final synchronized reset did not release logical credit");

  Fixture exact({total, 1});

  exact.terminal.setRasterFrame(frame());
  check(exact.terminal.submit("CELL").has_value(), "exact aggregate byte cap rejected wrapper");
  check(exact.flush().pending == 0, "exact cap did not flush");

  Fixture shortLimit({total - 1, 1});

  shortLimit.terminal.setRasterFrame(frame());
  check(!shortLimit.terminal.submit("CELL") && shortLimit.fake->submissions == 0,
        "synchronized suffix escaped aggregate byte cap");

  auto invalid = frame();

  invalid->images.front().opaqueCells = rect(2, 3, 2, 2);
  f.terminal.setRasterFrame(invalid);
  check(!f.terminal.submit("BAD"), "opaque cells outside placement reached transport");
  std::cout << "synchronized batch: " << total << " bytes, prefix " << prefix << " bytes\n";
}

void progressAndOwnership() {
  Fixture f;

  auto first = frame();
  std::weak_ptr<const reader::RasterFrame> firstLife = first;
  f.terminal.setRasterFrame(first);
  check(f.fake->submissions == 0, "setRasterFrame performed I/O");
  check(f.terminal.submit("CELL").has_value(), "submit failed");

  const auto batch = f.fake->batch;
  const auto prefix = batch.find("CELL");
  const auto total = batch.size();

  f.fake->results = {{TerminalStatus::DEADLINE, prefix - 1, total - prefix + 1, {}},
                     {TerminalStatus::STOPPED, 3, total - prefix - 2, {}},
                     {TerminalStatus::DEADLINE, 2, total - prefix - 4, {}},
                     {TerminalStatus::DEADLINE, total - prefix - 5, 1, {}},
                     {TerminalStatus::PROGRESS, 1, 0, {}}};

  auto second = frame(8, 9);

  f.terminal.setRasterFrame(second);
  first.reset();
  check(!firstLife.expired(), "pending frame resources lost");

  auto result = f.flush();

  check(result.completed == 0 && result.pending == 4, "prefix credited as cells");
  result = f.flush();
  check(result.completed == 2 && result.pending == 2 && result.status == TerminalStatus::STOPPED,
        "body partial accounting failed");
  result = f.flush();
  check(result.completed == 1 && result.pending == 1, "last cell credit was not held");
  result = f.flush();
  check(result.completed == 0 && result.pending == 1, "SIXEL suffix committed early");
  result = f.flush();
  check(result.completed == 1 && result.pending == 0, "final logical credit missing");
  check(f.fake->wire == batch && f.fake->submissions == 1, "retry replayed or lost actual bytes");
  check(f.terminal.submit("NEW").has_value(), "next transaction rejected");

  const auto clear = f.fake->batch.find("\x1b[5;4H\x1b[2X");

  check(clear != std::string::npos && clear < f.fake->batch.find("NEW"), "old clear did not precede cell diff");
  check(f.fake->batch.find("\x1b[10;9H\x1bP") > f.fake->batch.find("NEW"), "new raster placement missing");
  check(!firstLife.expired(), "old committed resources lost before clear completion");
  check(f.flush().pending == 0 && firstLife.expired(), "old resources not retired at commit");
  f.terminal.setRasterFrame({});
  check(f.terminal.submit("REMOVE").has_value(), "remove submit failed");
  check(f.fake->batch.find("\x1b[10;9H\x1b[2X") < f.fake->batch.find("REMOVE"), "new committed metadata not used");
  check(f.flush().pending == 0, "remove incomplete");
  check(f.terminal.submit("TEXT").has_value(), "text submit failed");
  check(f.fake->batch.find("\x1b[2X") == std::string::npos, "removed images remained in metadata");
  check(f.flush().pending == 0, "text flush failed");
}

void singleByteAndZeroPendingDeadline() {
  Fixture f;
  f.terminal.setRasterFrame(frame());
  check(f.terminal.submit("x").has_value(), "one-byte submit failed");

  const auto total = f.fake->batch.size();

  f.fake->results = {{TerminalStatus::DEADLINE, total, 0, {}}, {TerminalStatus::PROGRESS, 0, 0, {}}};

  auto result = f.flush();

  check(result.completed == 0 && result.pending == 1, "deadline committed without progress completion");
  result = f.flush();
  check(result.completed == 1 && result.pending == 0, "one-byte completion not released");
}

void rejectionAndValidation() {
  Fixture f;
  f.terminal.setRasterFrame(frame());
  check(f.terminal.submit("").has_value() && f.fake->submissions == 0, "empty diff emitted images");
  f.fake->reject = true;
  check(!f.terminal.submit("CELL"), "delegate rejection ignored");
  f.fake->reject = false;
  check(f.terminal.submit("CELL").has_value(), "rejection consumed desired state");
  check(!f.terminal.submit("OTHER"), "pending transaction replaced");
  check(f.flush().pending == 0, "valid flush failed");

  auto outside = frame(79, 24);

  f.terminal.setRasterFrame(outside);

  const auto count = f.fake->submissions;

  check(!f.terminal.submit("BAD") && f.fake->submissions == count, "unclipped image reached delegate");

  auto overlap = frame();

  overlap->images.push_back(overlap->images.front());
  f.terminal.setRasterFrame(overlap);
  check(!f.terminal.submit("BAD") && f.fake->submissions == count, "overlapping images reached delegate");

  auto badPayload = frame();

  badPayload->images.front().payload = std::make_shared<const std::string>("\x1bPqno ST");
  f.terminal.setRasterFrame(badPayload);
  check(!f.terminal.submit("BAD") && f.fake->submissions == count, "incomplete DCS reached delegate");
  Fixture limited({80, 1});
  limited.terminal.setRasterFrame(frame());
  check(!limited.terminal.submit(std::string(100, 'x')) && limited.fake->submissions == 0,
        "oversized batch reached delegate");
  limited.terminal.setRasterFrame(overlap);
  check(!limited.terminal.submit("x") && limited.fake->submissions == 0, "tile cap ignored");
}

void resizeBetweenPrepareAndSubmit() {
  Fixture f;

  auto old = frame(25, 4);

  f.terminal.setRasterFrame(old);
  check(f.terminal.submit("ORIGINAL").has_value(), "resize setup submit failed");
  check(f.flush().pending == 0, "resize setup did not commit");

  // Even a fitting image belongs to stale geometry. Suppress the entire raster
  // snapshot, and commit what was actually sent rather than the desired images.
  auto stale = frame(30, 8);

  f.terminal.setRasterFrame(stale);
  f.fake->viewport = {26, 12};
  f.fake->reject = true;

  const auto rejected = f.terminal.submit("REJECTED");

  check(!rejected && rejected.error().kind == TerminalErrorKind::OUTPUT_LIMIT,
        "resize race was rejected before reaching the transport");
  f.fake->reject = false;
  stale = frame(20, 8);
  f.terminal.setRasterFrame(stale);
  check(f.terminal.submit("SHRUNK").has_value(), "resize race poisoned a valid prepared frame");
  check(f.fake->batch.find("\x1bP") == std::string::npos, "stale raster emitted after resize");
  check(f.fake->batch.find("\x1b[5;26H\x1b[1X") < f.fake->batch.find("SHRUNK"),
        "old image was not cleared before resize cell diff");

  auto current = frame(8, 4);

  current->viewport = f.fake->viewport;
  f.terminal.setRasterFrame(current);
  check(f.flush().pending == 0, "suppressed resize frame did not complete");
  check(f.terminal.submit("CURRENT").has_value(), "fresh resized frame rejected");
  check(f.fake->batch.find("\x1b[2X") == std::string::npos,
        "suppressed desired image was falsely committed and cleared");
  check(f.fake->batch.find("\x1b[5;9H\x1bP") != std::string::npos, "fresh viewport raster was not restored");
  check(f.flush().pending == 0, "fresh resized raster did not commit");

  f.terminal.setRasterFrame({});
  check(f.terminal.submit("REMOVE").has_value(), "remove resized image failed");
  check(f.fake->batch.find("\x1b[5;9H\x1b[2X") < f.fake->batch.find("REMOVE"),
        "actual resized image metadata was not committed");
  check(f.flush().pending == 0, "resized image clear did not complete");

  auto unknown = frame();

  unknown->viewport = {};
  f.terminal.setRasterFrame(unknown);

  const auto before = f.fake->submissions;

  check(!f.terminal.submit("UNKNOWN") && f.fake->submissions == before,
        "image with missing captured viewport reached transport");

  f.terminal.setRasterFrame(current);
  f.fake->viewport = {80, 25};
  check(f.terminal.submit("GROWN").has_value(), "growth resize rejected prepared frame");
  check(f.fake->batch.find("\x1bP") == std::string::npos, "stale smaller raster emitted after growth");
  check(f.flush().pending == 0, "growth resize did not complete");
}

void failureAndClose() {
  for (const auto mode : {0, 1, 2, 3}) {
    Fixture f;
    check(f.terminal.submit("CELL").has_value(), "error setup failed");

    const auto total = f.fake->batch.size();

    if (mode == 0)
      f.fake->results.push_back({TerminalStatus::DEADLINE, 0, total, TerminalError{TerminalErrorKind::SYSTEM, 42}});
    if (mode == 1)
      f.fake->results.push_back({static_cast<TerminalStatus>(999), 0, total, {}});
    if (mode == 2)
      f.fake->results.push_back({TerminalStatus::PROGRESS, 1, total, {}});
    if (mode == 3)
      f.fake->results.push_back({TerminalStatus::PROGRESS, total - 1, 1, {}});

    const auto result = f.flush();

    check(result.status == TerminalStatus::FAILED && result.error && result.pending == 4,
          "transport error or inconsistency did not poison");
    if (mode == 0)
      check(result.error->native_code == 42, "native error was replaced");
    check(!f.terminal.submit("NEXT"), "poisoned output accepted another frame");
    check(!f.terminal.close() && f.fake->closes == 1, "close hid failure or skipped delegate");
    check(f.terminal.close().has_value() && f.fake->closes == 1, "close not idempotent");
  }
  Fixture f;
  f.terminal.setRasterFrame(frame());
  check(f.terminal.submit("CELL").has_value(), "close setup failed");

  const auto pendingBatch = f.fake->batch;

  check(f.terminal.close().has_value() && f.fake->wire == pendingBatch + "\x18\x1b[?2026l" &&
          f.fake->submissions == 2 && f.fake->closes == 1,
        "close did not finish pending batch and reset synchronized output before native cleanup");
  check(!f.terminal.submit("AFTER"), "closed terminal accepted output");
}

void synchronizedClose() {
  Fixture idle;

  check(idle.terminal.close().has_value() && idle.fake->wire == "\x18\x1b[?2026l" && idle.fake->submissions == 1 &&
          idle.fake->closes == 1,
        "idle close omitted ordered synchronized reset");
  check(idle.terminal.close().has_value() && idle.fake->submissions == 1 && idle.fake->closes == 1,
        "idle close replayed reset");

  Fixture blocked;

  check(blocked.terminal.submit("CELL").has_value(), "blocked close setup failed");
  blocked.fake->holdLast = true;

  const auto result = blocked.terminal.close();

  check(!result && result.error().kind == TerminalErrorKind::OUTPUT_UNCERTAIN && blocked.fake->submissions == 1 &&
          blocked.fake->closes == 1,
        "uncertain close competed with pending delegate output");

  Fixture rejected;

  rejected.fake->reject = true;
  check(!rejected.terminal.close() && rejected.fake->submissions == 1 && rejected.fake->closes == 1,
        "reset rejection hid error or skipped native close");

  Fixture incomplete;

  incomplete.fake->holdLast = true;
  check(!incomplete.terminal.close() && incomplete.fake->submissions == 1 && incomplete.fake->closes == 1,
        "incomplete reset hid uncertainty or replayed cleanup");
}

void writerCommitBoundary() {
  Fixture f;
  portals::FrameWriter writer(f.terminal);

  auto cells = portals::CellBuffer::from({80, 25});

  check(cells.has_value(), "cell frame allocation failed");
  f.terminal.setRasterFrame(frame());
  check(writer.submit(std::move(*cells)).has_value(), "FrameWriter submit failed");
  f.fake->holdLast = true;

  auto result = writer.flush(std::chrono::steady_clock::now() + std::chrono::seconds{1});

  check(result.pending == 1 && writer.pending() && !writer.committedFrame() && !writer.poisoned(),
        "FrameWriter committed before actual graphics/reset suffix");
  result = writer.flush(std::chrono::steady_clock::now() + std::chrono::seconds{1});
  check(result.pending == 0 && !writer.pending() && writer.committedFrame() && !writer.poisoned(),
        "FrameWriter did not commit completed raster transaction");
}

void preflightBackpressure() {
#ifdef _WIN32
  HANDLE input{}, output{};
  check(CreatePipe(&input, &output, nullptr, 4096) != FALSE, "CreatePipe failed");

  const auto started = std::chrono::steady_clock::now();

  bool cancelled = false;

  try {
    reader::detail::writePreflight(output, std::string(65536, 'x'), std::chrono::milliseconds{40});
  } catch (const reader::ReaderError &) {
    cancelled = true;
  }

  const auto elapsed = std::chrono::steady_clock::now() - started;

  CloseHandle(output);
  CloseHandle(input);
  check(cancelled, "preflight watchdog did not cancel blocked pipe output");
  check(elapsed < std::chrono::seconds{3}, "preflight cancellation exceeded test bound");
#endif
}

void forwarding() {
  Fixture f;
  check(f.terminal.cellSize() == reader::PixelSize{10, 20}, "graphic cell size changed");
  check(f.terminal.size().value() == portals::CellSize{80, 25}, "size not forwarded");
  check(f.terminal.terminalReports(), "protocol capability not forwarded");
  check(f.terminal.read(std::chrono::steady_clock::now(), {}).status == TerminalStatus::STOPPED && f.fake->reads == 1,
        "input not forwarded");
  check(f.terminal.protocol(portals::InputModeReport{1006, 1}).has_value() && f.fake->protocols == 1,
        "protocol not forwarded");
  check(f.terminal.pointerMetrics(true).has_value() && f.fake->metrics == 1, "metrics not forwarded");
}
} // namespace

int main() {
  try {
    exposedRasterClears();
    synchronizedBatch();
    progressAndOwnership();
    singleByteAndZeroPendingDeadline();
    rejectionAndValidation();
    resizeBetweenPrepareAndSubmit();
    failureAndClose();
    synchronizedClose();
    forwarding();
    writerCommitBoundary();
    preflightBackpressure();
    std::cout << "terminal tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
