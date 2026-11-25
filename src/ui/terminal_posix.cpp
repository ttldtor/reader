// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "terminal_posix.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace reader::detail {
namespace {
using portals::TerminalError;
using portals::TerminalErrorKind;
using portals::TerminalStatus;
constexpr auto SETUP_BUDGET = std::chrono::milliseconds{2000};
constexpr auto QUEUED_INPUT_SLICE = std::chrono::milliseconds{1};
constexpr std::size_t MAX_PREFLIGHT_BYTES = 4096;
constexpr int MAX_CELL_UNITS = 256;

[[noreturn]] void terminalFailure(std::string_view operation, const TerminalError &error) {
  throw ReaderError(ErrorCode::IO_ERROR, std::string(operation) + " (kind " +
                                           std::to_string(static_cast<int>(error.kind)) + ", errno " +
                                           std::to_string(error.native_code) + ", restoration " +
                                           std::to_string(error.restoration_code) + ")");
}

std::optional<PixelSize> parseCellReply(std::string_view bytes) {
  constexpr std::string_view PREFIX = "\x1b[6;";

  if (!bytes.starts_with(PREFIX) || !bytes.ends_with('t')) {
    return {};
  }

  bytes.remove_prefix(PREFIX.size());
  bytes.remove_suffix(1);

  const auto separator = bytes.find(';');

  if (separator == std::string_view::npos) {
    return {};
  }

  const auto dimension = [](std::string_view text) -> std::optional<int> {
    int value{};

    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);

    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || value <= 0 || value > MAX_CELL_UNITS) {
      return {};
    }

    return value;
  };

  const auto height = dimension(bytes.substr(0, separator));
  const auto width = dimension(bytes.substr(separator + 1));

  if (!height || !width) {
    return {};
  }

  return PixelSize{*width, *height};
}

struct Geometry {
  PixelSize cell;
  std::string retained;
};

class GeometryProbe {
public:
  explicit GeometryProbe(portals::TerminalSession &session)
      : session_(session), decoder_(portals::InputDecoder::create()) {
    // Retain exact bytes while using the public paste-aware parser solely to
    // locate complete CSI boundaries. CSI 6 is not a Portals protocol report.
    retained_.reserve(MAX_PREFLIGHT_BYTES);
  }

  Geometry query() {
    const auto deadline = std::chrono::steady_clock::now() + SETUP_BUDGET;

    // Existing queued lookalikes are not eligible as this query's reply. Feed
    // them too, so a bracketed paste cannot open a false geometry boundary.
    for (;;) {
      auto input = session_.read(std::min(deadline, std::chrono::steady_clock::now() + QUEUED_INPUT_SLICE));

      if (input.status == TerminalStatus::DEADLINE) {
        break;
      }

      accept(input, MAX_PREFLIGHT_BYTES);

      if (std::chrono::steady_clock::now() >= deadline) {
        throw ReaderError(ErrorCode::IO_ERROR, "Terminal input did not become idle for geometry query");
      }
    }

    const auto eligible = retained_.size();
    const auto submitted = session_.submit("\x1b[16t");

    if (!submitted) {
      terminalFailure("Submit terminal geometry query", submitted.error());
    }

    const auto written = session_.flush(deadline);

    if (written.error) {
      terminalFailure("Write terminal geometry query", *written.error);
    }

    if (written.status != TerminalStatus::PROGRESS || written.pending != 0) {
      throw ReaderError(ErrorCode::IO_ERROR, "Terminal geometry query output timed out");
    }

    while (std::chrono::steady_clock::now() < deadline) {
      auto input = session_.read(deadline);

      if (input.status == TerminalStatus::DEADLINE) {
        break;
      }

      if (auto cell = accept(input, eligible)) {
        return {*cell, std::move(retained_)};
      }
    }

    throw ReaderError(ErrorCode::IO_ERROR,
                      "Terminal did not report CSI16t graphic cell geometry; use --cell-size WIDTHxHEIGHT");
  }

private:
  std::optional<PixelSize> accept(const portals::TerminalRead &input, std::size_t eligible) {
    if (input.error) {
      terminalFailure("Read terminal geometry reply", *input.error);
    }

    if (input.status != TerminalStatus::PROGRESS) {
      throw ReaderError(ErrorCode::IO_ERROR, "Terminal input ended during geometry query");
    }

    if (input.bytes.size() > MAX_PREFLIGHT_BYTES - retained_.size()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Too much terminal input during geometry query");
    }

    const auto begin = retained_.size();

    retained_ += input.bytes;

    for (std::size_t offset = 0; offset < input.bytes.size();) {
      const auto step = decoder_->next(std::string_view(input.bytes).substr(offset, 1), 0);

      if (!step) {
        throw ReaderError(ErrorCode::IO_ERROR, "Cannot parse terminal geometry input");
      }

      offset += step->consumed;

      if (!step->event) {
        continue;
      }

      const auto *issue = std::get_if<portals::InputIssue>(&*step->event);

      if (!issue || issue->kind != portals::InputIssueKind::UNKNOWN_SEQUENCE || issue->begin < eligible ||
          issue->end > begin + offset || issue->begin > issue->end) {
        continue;
      }

      const auto length = static_cast<std::size_t>(issue->end - issue->begin);
      const auto index = static_cast<std::size_t>(issue->begin);
      const auto cell = parseCellReply(std::string_view(retained_).substr(index, length));

      if (cell) {
        retained_.erase(index, length);

        return cell;
      }
    }

    return {};
  }

  portals::TerminalSession &session_;
  std::expected<portals::InputDecoder, portals::InputError> decoder_;
  std::string retained_;
};

// Input consumed before native setup must precede the native owner's own
// retained startup bytes. This adapter never interprets or writes that prefix.
class RetainedInputTerminal final : public portals::ApplicationTerminal {
public:
  RetainedInputTerminal(std::unique_ptr<portals::ApplicationTerminal> delegate, std::string prefix)
      : delegate_(std::move(delegate)), prefix_(std::move(prefix)) {
  }

  portals::TerminalRead read(portals::TerminalDeadline deadline, std::stop_token stop) override {
    if (closed_) {
      return {TerminalStatus::FAILED, {}, {}, {}, TerminalError{TerminalErrorKind::CLOSED}};
    }

    if (stop.stop_requested()) {
      return {TerminalStatus::STOPPED, {}, {}, {}, {}};
    }

    if (std::chrono::steady_clock::now() >= deadline) {
      return {TerminalStatus::DEADLINE, {}, {}, {}, {}};
    }

    if (!prefix_.empty()) {
      return {TerminalStatus::PROGRESS, std::exchange(prefix_, {}), {}, {}, {}};
    }

    return delegate_->read(deadline, stop);
  }

  std::expected<portals::CellSize, TerminalError> size() const override {
    return delegate_->size();
  }

  std::expected<void, TerminalError> submit(std::string bytes) override {
    return delegate_->submit(std::move(bytes));
  }

  portals::TerminalWrite flush(portals::TerminalDeadline deadline, std::stop_token stop) override {
    return delegate_->flush(deadline, stop);
  }

  std::expected<void, TerminalError> close() noexcept override {
    closed_ = true;
    prefix_.clear();

    return delegate_->close();
  }

  portals::PointerCaptureCapabilities pointerCaptureCapabilities() const noexcept override {
    return delegate_->pointerCaptureCapabilities();
  }

  bool terminalReports() const noexcept override {
    return delegate_->terminalReports();
  }

  std::expected<void, TerminalError> protocol(const portals::InputProtocolEvent &report) override {
    return delegate_->protocol(report);
  }

  std::expected<void, TerminalError> pointerMetrics(bool usable) override {
    return delegate_->pointerMetrics(usable);
  }

private:
  std::unique_ptr<portals::ApplicationTerminal> delegate_;
  std::string prefix_;
  bool closed_{};
};
} // namespace

std::unique_ptr<MixedTerminal> openPosixReaderTerminal(const ReaderTerminalOptions &options) {
  const portals::NativeTerminalHandles handles{STDIN_FILENO, STDOUT_FILENO};
  portals::TerminalOptions nativeOptions;

  nativeOptions.max_output_bytes = options.mixed.maxFrameBytes;

  Geometry geometry;

  if (options.cell) {
    geometry.cell = *options.cell;
  } else {
    auto probeOptions = nativeOptions;

    // Stop reading at the geometry reply boundary. The managed owner starts a
    // fresh paste-aware decoder, so it must receive every later byte itself.
    probeOptions.max_input_bytes = 1;

    auto probeSession = portals::TerminalSession::open(handles, probeOptions);

    if (!probeSession) {
      terminalFailure("Open POSIX terminal geometry probe", probeSession.error());
    }

    GeometryProbe probe(*probeSession);

    geometry = probe.query();

    if (const auto restored = probeSession->close(); !restored) {
      terminalFailure("Restore POSIX geometry probe", restored.error());
    }
  }

  auto native = portals::openNativeApplicationTerminal(handles, nativeOptions, SETUP_BUDGET, true,
                                                       portals::NativeScreenMode::ALTERNATE_SCREEN);

  if (!native) {
    terminalFailure("Open native POSIX Portals terminal", native.error());
  }

  auto terminal = std::make_unique<RetainedInputTerminal>(std::move(*native), std::move(geometry.retained));

  return std::make_unique<MixedTerminal>(std::move(terminal), geometry.cell, options.mixed);
}
} // namespace reader::detail
