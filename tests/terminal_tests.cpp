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
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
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
  std::expected<portals::CellSize, TerminalError> size() const override { return viewport; }
  std::expected<void, TerminalError> close() noexcept override {
    ++closes;
    return {};
  }
  bool terminalReports() const noexcept override { return true; }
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
  explicit Fixture(reader::MixedLimits limits = {}) : terminal(makeFake(), {10, 20}, limits) {}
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
  result->images.push_back(
    {*portals::CellRect::from({x, y}, {2, 2}),
     std::make_shared<const std::string>("\x1bP0;1q\"1;1;20;40#0;2;0;0;0!20~-\x1b\\")});
  return result;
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
  check(clear != std::string::npos && clear < f.fake->batch.find("NEW"),
        "old clear did not precede cell diff");
  check(f.fake->batch.find("\x1b[10;9H\x1bP") > f.fake->batch.find("NEW"), "new raster placement missing");
  check(!firstLife.expired(), "old committed resources lost before clear completion");
  check(f.flush().pending == 0 && firstLife.expired(), "old resources not retired at commit");
  f.terminal.setRasterFrame({});
  check(f.terminal.submit("REMOVE").has_value(), "remove submit failed");
  check(f.fake->batch.find("\x1b[10;9H\x1b[2X") < f.fake->batch.find("REMOVE"),
        "new committed metadata not used");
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
      f.fake->results.push_back(
        {TerminalStatus::DEADLINE, 0, total, TerminalError{TerminalErrorKind::SYSTEM, 42}});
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
  check(f.terminal.close().has_value() && f.fake->offset == f.fake->batch.size() && f.fake->closes == 1,
        "close did not finish pending batch before native cleanup");
  check(!f.terminal.submit("AFTER"), "closed terminal accepted output");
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
  check(f.terminal.read(std::chrono::steady_clock::now(), {}).status == TerminalStatus::STOPPED &&
          f.fake->reads == 1,
        "input not forwarded");
  check(f.terminal.protocol(portals::InputModeReport{1006, 1}).has_value() && f.fake->protocols == 1,
        "protocol not forwarded");
  check(f.terminal.pointerMetrics(true).has_value() && f.fake->metrics == 1, "metrics not forwarded");
}
} // namespace

int main() {
  try {
    progressAndOwnership();
    singleByteAndZeroPendingDeadline();
    rejectionAndValidation();
    resizeBetweenPrepareAndSubmit();
    failureAndClose();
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
