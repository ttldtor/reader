// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include <reader/csv_window_model.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

namespace {
using namespace reader;
using namespace portals;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <class T, class E> T take(std::expected<T, E> value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }

  return std::move(*value);
}

template <class F> auto worker(F operation) {
  return std::async(std::launch::async, std::move(operation)).get();
}

constexpr std::uint64_t EPOCH = 17;
const std::string ELLIPSIS = "\xE2\x80\xA6";

class MemoryText final : public ByteDocumentProvider {
public:
  explicit MemoryText(std::string text) : text_(std::move(text)) {
  }

  ByteDocumentCapabilities capabilities() const noexcept override {
    ByteDocumentCapabilities result;

    result.seekable = true;
    result.readSessions = true;

    return result;
  }

  std::expected<ByteDocumentMetadata, DocumentError> metadata(std::stop_token stop) override {
    if (stop.stop_requested()) {
      return std::unexpected(DocumentError{SourceError::CANCELLED});
    }

    return ByteDocumentMetadata{1, static_cast<std::uint64_t>(text_.size())};
  }

  std::expected<ByteReadResult, DocumentError> read(const ByteReadCommand &command, std::span<std::byte> destination,
                                                    std::stop_token stop) override {
    if (stop.stop_requested()) {
      return std::unexpected(DocumentError{SourceError::CANCELLED});
    }

    const auto extent = static_cast<std::uint64_t>(text_.size());

    if (command.dataRevision != 1 || command.offset > extent) {
      return std::unexpected(DocumentError{SourceError::REVISION_CHANGED});
    }

    const auto offset = static_cast<std::size_t>(command.offset);
    const auto count = std::min(destination.size(), text_.size() - offset);

    for (std::size_t index = 0; index < count; ++index) {
      destination[index] = static_cast<std::byte>(static_cast<unsigned char>(text_[offset + index]));
    }

    return ByteReadResult{count, static_cast<std::uint64_t>(offset) + static_cast<std::uint64_t>(count) == extent};
  }

  class Session final : public ByteDocumentReadSession {
  public:
    Session(MemoryText &source, ByteDocumentMetadata info) : source_(source), metadata_(info) {
    }

    ByteDocumentMetadata metadata() const noexcept override {
      return metadata_;
    }

    std::expected<ByteReadResult, DocumentError> read(const ByteReadCommand &command, std::span<std::byte> destination,
                                                      std::stop_token stop) override {
      return source_.read(command, destination, stop);
    }

    std::expected<void, DocumentError> seal(std::stop_token stop) override {
      if (stop.stop_requested())
        return std::unexpected(DocumentError{SourceError::CANCELLED});

      return {};
    }

  private:
    MemoryText &source_;
    ByteDocumentMetadata metadata_;
  };

  std::expected<std::unique_ptr<ByteDocumentReadSession>, DocumentError>
  openReadSession(std::stop_token stop) override {
    auto info = metadata(stop);

    if (!info)
      return std::unexpected(info.error());

    return std::unique_ptr<ByteDocumentReadSession>(new Session(*this, *info));
  }

private:
  const std::string text_;
};

struct WindowFixture {
  std::shared_ptr<SourceBudget> root;
  std::shared_ptr<const CsvWindow> window;
  std::uint64_t epoch{};
};

WindowFixture sealedWindow(std::string content, CsvFileOptions options = {}) {
  WindowFixture fixture;

  fixture.root =
    take(SourceBudget::create({.maxBytes = 8 * 1024 * 1024}), "Cannot create a bounded CSV model test root");
  fixture.epoch = EPOCH;

  auto provider = std::make_shared<MemoryText>(std::move(content));
  auto source = TextFileSource::create(provider, fixture.root, {}, {.pageBytes = 4096});
  auto reader = CsvFileReader::create(std::move(source), EPOCH, options);
  auto progress = worker([reader] {
    for (;;) {
      auto advanced = reader->advance({0, 1});

      if (!advanced) {
        throw std::runtime_error("CSV backend failed: " + advanced.error().message);
      }

      if (advanced->state == CsvReadState::READY) {
        return *advanced;
      }

      if (advanced->state == CsvReadState::END) {
        throw std::runtime_error("CSV fixture ended before yielding a sealed window");
      }
    }
  });

  check(progress.window != nullptr, "CSV backend returned READY without a sealed window");
  fixture.window = progress.window;
  return fixture;
}

void previewEscapesAndTruncation() {
  const std::string empty;
  const std::string controls = "a\r\nb\tc\x1b[31m\x7f\xC2\x85";
  const std::string expected = "a\\r\\nb\\tc [31m  ";

  check(csvCellPreview(empty) == empty, "empty cell preview must be empty");
  check(csvCellPreview(controls) == expected,
        "preview must show CR/LF/TAB escapes and sanitize other terminal controls");
  check(controls == "a\r\nb\tc\x1b[31m\x7f\xC2\x85", "preview mutated its source cell");

  const std::string eAcute = "\xC3\xA9";
  const std::string utf8 = eAcute + "a";

  check(csvCellPreview(utf8, 1) == ELLIPSIS, "cut inside a UTF-8 scalar retained a partial scalar");
  check(csvCellPreview(utf8, 2) == eAcute + ELLIPSIS, "scalar-boundary truncation lost a complete scalar");
  check(csvCellPreview(utf8, 3) == utf8, "preview cut a cell that fits maxBytes");

  const std::string emoji = "\xF0\x9F\x98\x80";
  const std::string emojiCell = emoji + "x";

  check(csvCellPreview(emojiCell, 3) == ELLIPSIS, "cut inside a four-byte scalar kept partial bytes");
  check(csvCellPreview(emojiCell, 4) == emoji + ELLIPSIS, "four-byte scalar lost at truncation boundary");
  check(csvCellPreview(emojiCell, 5) == emojiCell, "four-byte scalar cell did not fit its exact bound");

  const std::string longCell(600, 'a');

  check(csvCellPreview(longCell) == std::string(256, 'a') + ELLIPSIS,
        "default preview bound must truncate at 256 source bytes and append an ellipsis");
  check(csvCellPreview(longCell, 0) == ELLIPSIS, "zero-byte bound must show an ellipsis for a nonempty cell");
  check(csvCellPreview(empty, 0).empty(), "zero-byte bound must keep an empty cell empty");
  check(csvCellPreview("a\rb", 2) == std::string("a\\r") + ELLIPSIS,
        "escape expansion must not happen after the truncation boundary");

  bool invalidRejected{};

  try {
    (void)csvCellPreview("\xFF", 4);
  } catch (const ReaderError &error) {
    invalidRejected = error.code == ErrorCode::INVALID_DOCUMENT;
  }

  check(invalidRejected, "preview must report invalid retained UTF-8 through sanitizeText");

  invalidRejected = false;

  const std::string invalidPrefix = "\xFF"
                                    "abc";

  try {
    (void)csvCellPreview(invalidPrefix, 1);
  } catch (const ReaderError &error) {
    invalidRejected = error.code == ErrorCode::INVALID_DOCUMENT;
  }

  check(invalidRejected, "preview must not hide invalid UTF-8 inside the retained prefix");
}

void modelReadsAndLocates() {
  const std::string content =
    "alpha,\"line1\r\nline2\",tail\r\nbeta,\"tab\tcell\",omega\r\ngamma,plain,\"quoted \"\"cell\"\"\"";
  CsvFileOptions options;

  options.maxRecords = 2;

  auto fixture = sealedWindow(content, options);
  const auto &records = fixture.window->rows();

  check(records.size() == 2, "bounded CSV window fixture did not admit exactly two rows");

  auto model = CsvWindowModel::create(fixture.window, 77);

  check(model != nullptr, "model factory returned null");
  check(model->revision() == 77, "model revision must come from the caller");
  check(model->rowCount() == static_cast<std::uint64_t>(records.size()),
        "model rowCount must equal only the sealed window row count");
  check(model->window() == fixture.window, "model window getter must return the owning window pin");

  const auto all = model->read({0, static_cast<std::size_t>(model->rowCount())});

  check(all.state == RangeState::READY && all.error.empty() && all.rows.size() == records.size(),
        "complete in-bounds read must be READY with exactly the window rows");

  for (std::size_t index = 0; index < records.size(); ++index) {
    check(all.rows[index].value.record == &records[index],
          "model rows must borrow complete records from the pinned window");
    check(all.rows[index].id.value == records[index].ordinal + 1, "RowId value must be the checked ordinal+1 identity");
    check(all.rows[index].id.generation == fixture.epoch, "RowId generation must be the window sourceEpoch");
  }

  check(records[0].cells.size() == 3 && records[0].cells[0] == "alpha" && records[0].cells[1] == "line1\r\nline2" &&
          records[0].cells[2] == "tail",
        "first immutable CSV record cells changed");
  check(records[1].cells.size() == 3 && records[1].cells[0] == "beta" && records[1].cells[1] == "tab\tcell" &&
          records[1].cells[2] == "omega",
        "second immutable CSV record cells changed");

  const auto preview = csvCellPreview(records[0].cells[1]);

  check(preview == "line1\\r\\nline2", "cell preview did not escape the original CR/LF cell");
  check(records[0].cells[1] == "line1\r\nline2", "cell preview replaced or truncated the stored cell");

  const auto tail = model->read({1, 1});

  check(tail.state == RangeState::READY && tail.rows.size() == 1 && tail.rows.data() == all.rows.data() + 1,
        "overlapping read did not borrow the same immutable row storage");

  const auto bounded = ModelRange<CsvTableRow>::read(model, {0, 1}, 1);

  check(bounded.has_value() && bounded->state() == RangeState::READY && bounded->rows().size() == 1 &&
          bounded->dataRevision() == 77 && bounded->rows().front().value.record == &records[0],
        "ModelRange integration rejected the immutable window snapshot");

  const auto end = model->read({2, 0});

  check(end.state == RangeState::READY && end.rows.empty() && end.error.empty(),
        "empty range at window end must be READY");

  const auto invalid = [&](RowRange range, const char *message) {
    const auto result = model->read(range);

    check(result.state == RangeState::FAILED && result.rows.empty() && !result.error.empty(), message);
  };

  invalid({3, 0}, "out-of-bounds empty range was not rejected");
  invalid({2, 1}, "out-of-bounds nonempty range was not rejected");
  invalid({0, 3}, "range larger than the window was not rejected");
  invalid({std::numeric_limits<std::uint64_t>::max(), 1}, "overflowing first row was not rejected");
  invalid({1, std::numeric_limits<std::size_t>::max()}, "overflowing count was not rejected");

  const auto found = model->locateRow({records[1].ordinal + 1, fixture.epoch});

  check(found.state == RowLookupState::FOUND && found.index == 1, "locateRow did not resolve the full window RowId");
  check(model->locateRow({0, fixture.epoch}).state == RowLookupState::NOT_FOUND, "zero RowId value was found");
  check(model->locateRow({records[0].ordinal + 1, 0}).state == RowLookupState::NOT_FOUND,
        "zero RowId generation was found");
  check(model->locateRow({records[0].ordinal + 1, fixture.epoch + 1}).state == RowLookupState::NOT_FOUND,
        "foreign RowId generation was found");
  check(model->locateRow({records[1].ordinal + 2, fixture.epoch}).state == RowLookupState::NOT_FOUND,
        "row outside the finite window was found");

  bool rejected{};

  try {
    (void)CsvWindowModel::create(nullptr, 1);
  } catch (const ReaderError &error) {
    rejected = error.code == ErrorCode::INVALID_DOCUMENT;
  }

  check(rejected, "null window must be rejected");

  rejected = false;

  try {
    (void)CsvWindowModel::create(fixture.window, 0);
  } catch (const ReaderError &error) {
    rejected = error.code == ErrorCode::INVALID_DOCUMENT;
  }

  check(rejected, "zero modelRevision must be rejected");

  auto secondModel = CsvWindowModel::create(fixture.window, 78);

  check(secondModel->revision() == 78 && secondModel->rowCount() == model->rowCount(),
        "replacement snapshot revision must remain caller-managed");
}

void budgetAdmissionAndWorkerDestruction() {
  auto fixture = sealedWindow("one,two\r\nthree,four\r\n");
  const auto baseline = fixture.root->usage().bytes;
  auto model = CsvWindowModel::create(fixture.window, 1);

  check(fixture.root->usage().bytes > baseline, "model creation did not reserve SourceCredit from the window budget");
  model.reset();
  check(fixture.root->usage().bytes == baseline, "model destruction did not return its metadata/vector SourceCredit");

  bool rejected{};

  {
    auto pressure = take(fixture.root->reserve({.bytes = fixture.root->options().maxBytes - baseline}),
                         "Cannot apply controlled shared-budget pressure");

    try {
      (void)CsvWindowModel::create(fixture.window, 2);
    } catch (const ReaderError &error) {
      rejected = error.code == ErrorCode::LIMIT_EXCEEDED;
    }

    check(rejected, "exhausted shared budget must reject model creation before storage growth");
    check(fixture.root->usage().bytes == fixture.root->options().maxBytes,
          "rejected model admission changed shared budget usage");
  }

  check(fixture.root->usage().bytes == baseline,
        "releasing budget pressure did not restore the retained window baseline");

  auto workerModel = CsvWindowModel::create(fixture.window, 3);

  check(fixture.root->usage().bytes > baseline, "worker-destruction fixture did not charge model credit");

  std::weak_ptr<const CsvWindowModel> lifetime;
  std::jthread destroy([owned = std::move(workerModel), &lifetime]() mutable {
    lifetime = owned;
    owned.reset();
  });

  destroy.join();
  check(lifetime.expired(), "final model owner was not destroyed on the worker thread");
  check(fixture.root->usage().bytes == baseline, "final worker destruction did not return the model SourceCredit");
}
} // namespace

int main() {
  try {
    previewEscapesAndTruncation();
    modelReadsAndLocates();
    budgetAdmissionAndWorkerDestruction();
    std::cout << "CSV window model and bounded preview tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << "CSV window model failure: " << error.what() << '\n';

    return 1;
  }
}
