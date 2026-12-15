// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <reader/csv_file.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <thread>
#include <utility>

namespace reader {
namespace {
using namespace portals;

constexpr std::size_t READER_METADATA_BYTES = 16 * 1024;
constexpr std::size_t WINDOW_METADATA_BYTES = 4096;
constexpr std::size_t MAX_DIAGNOSTIC_BYTES = 512;
constexpr std::size_t MAX_WINDOW_RECORDS = 64;

struct Abort {
  CsvReadFailure failure;
};

CsvReadFailure sourceFailure(DocumentError cause, std::string message) {
  const auto category = cause.code == SourceError::WOULD_BLOCK || cause.code == SourceError::NO_MEMORY
                          ? ErrorCode::LIMIT_EXCEEDED
                          : ErrorCode::IO_ERROR;

  return {category, std::move(message), std::move(cause), {}};
}

[[noreturn]] void reject(SourceError code, const char *message) {
  throw Abort{sourceFailure(DocumentError{code}, message)};
}

std::size_t addSize(std::size_t left, std::size_t right) {
  if (right > std::numeric_limits<std::size_t>::max() - left)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV storage accounting overflow");

  return left + right;
}

std::size_t multiplySize(std::size_t value, std::size_t count) {
  if (count && value > std::numeric_limits<std::size_t>::max() / count)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV storage accounting overflow");

  return value * count;
}

std::uint64_t scalarEnd(const DecodedScalar &scalar) {
  if (scalar.byteLength > std::numeric_limits<std::uint64_t>::max() - scalar.byteOffset)
    reject(SourceError::POSITION_EXHAUSTED, "CSV original byte position overflow");

  return scalar.byteOffset + scalar.byteLength;
}

SourceCredit reserve(const std::shared_ptr<SourceBudget> &root, std::size_t bytes) {
  auto credit = root->reserve({.bytes = bytes});

  if (!credit)
    reject(credit.error(), "CSV shared storage budget is busy");

  return std::move(*credit);
}

std::size_t ownedCellBytes(const DelimitedTextRecord &record) {
  auto bytes = multiplySize(record.capacity(), sizeof(std::string));

  for (const auto &cell : record)
    bytes = addSize(bytes, addSize(cell.capacity(), 1));

  return bytes;
}

std::size_t utf8(char32_t scalar, std::array<std::uint8_t, 4> &out) {
  if (scalar <= 0x7f) {
    out[0] = static_cast<std::uint8_t>(scalar);

    return 1;
  }

  if (scalar <= 0x7ff) {
    out[0] = static_cast<std::uint8_t>(0xc0 | (scalar >> 6));
    out[1] = static_cast<std::uint8_t>(0x80 | (scalar & 0x3f));

    return 2;
  }

  if (scalar <= 0xffff && !(scalar >= 0xd800 && scalar <= 0xdfff)) {
    out[0] = static_cast<std::uint8_t>(0xe0 | (scalar >> 12));
    out[1] = static_cast<std::uint8_t>(0x80 | ((scalar >> 6) & 0x3f));
    out[2] = static_cast<std::uint8_t>(0x80 | (scalar & 0x3f));

    return 3;
  }

  if (scalar >= 0x10000 && scalar <= 0x10ffff) {
    out[0] = static_cast<std::uint8_t>(0xf0 | (scalar >> 18));
    out[1] = static_cast<std::uint8_t>(0x80 | ((scalar >> 12) & 0x3f));
    out[2] = static_cast<std::uint8_t>(0x80 | ((scalar >> 6) & 0x3f));
    out[3] = static_cast<std::uint8_t>(0x80 | (scalar & 0x3f));

    return 4;
  }
  reject(SourceError::INVALID_REPLY, "CSV decoder returned an invalid Unicode scalar");
}
} // namespace

namespace detail {
struct CsvCheckpoint {
  std::uint64_t ordinal{}, offset{};
  std::optional<DocumentDecoderCheckpoint> decoder;
};

struct CsvWork {
  SourceCredit parserCredit;
  SourceCredit windowCredit;
  CsvWindowRequest request;
  DocumentDecoder decoder;

  DelimitedTextParser parser;

  std::vector<CsvFileRecord> rows;
  std::optional<DelimitedTextRecord> emitted;
  std::optional<CsvFileRecord> overflow;
  std::optional<DecodedScalar> scalar;
  std::optional<DocumentDecoderCheckpoint> scalarBefore;
  std::optional<CsvCheckpoint> boundary;
  DocumentBytePage raw;
  std::size_t rawIndex{}, windowBytes{}, windowCells{};
  std::uint64_t inputOffset{}, ordinal{}, recordStart{}, scanned{};

  bool hasRaw{}, atRecordStart{true}, awaitingLf{}, full{}, decoderDone{}, parserDone{}, eof{};

  CsvWork(const CsvCheckpoint &start, CsvWindowRequest intent, const CsvFileOptions &options,
          DocumentDecoderOptions decoding, SourceCredit parserAllowance)
      : parserCredit(std::move(parserAllowance)), request(intent),
        decoder(start.decoder ? DocumentDecoder::restore(*start.decoder) : DocumentDecoder(decoding)),
        parser(
          options.delimiter,
          [this](DelimitedTextRecord value) {
            emitted = std::move(value);
          },
          options.parser),
        inputOffset(start.offset), ordinal(start.ordinal), recordStart(start.offset), scanned(start.offset) {
  }

  void startWindow(CsvWindowRequest intent, const CsvFileOptions &options, SourceCredit allowance) {
    windowCredit = std::move(allowance);
    rows.clear();
    rows.reserve(options.maxRecords);
    windowBytes = addSize(WINDOW_METADATA_BYTES, multiplySize(rows.capacity(), sizeof(CsvFileRecord)));
    windowCells = 0;
    full = false;
    request = intent;

    if (windowBytes > options.maxWindowBytes)
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV window metadata exceeds its owned-byte limit");
  }

  void append(CsvFileRecord record, const CsvFileOptions &options) {
    const auto bytes = ownedCellBytes(record.cells);

    if (bytes > options.maxWindowBytes - std::min(options.maxWindowBytes, windowBytes) ||
        record.cells.size() > options.maxWindowCells - std::min(options.maxWindowCells, windowCells)) {
      if (rows.empty())
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "One CSV record exceeds the configured window byte/cell limit");
      overflow = std::move(record);
      full = true;

      return;
    }
    windowBytes += bytes;
    windowCells += record.cells.size();
    rows.push_back(std::move(record));
    full = rows.size() == options.maxRecords;
  }
};

struct CsvFileState {
  SourceCredit metadataCredit;

  TextFileSource text;

  std::shared_ptr<SourceBudget> root;
  CsvFileOptions options;
  std::uint64_t epoch{}, latestGeneration{};
  std::optional<CsvWindowRequest> latestRequest;
  std::thread::id uiThread;
  std::atomic_flag active = ATOMIC_FLAG_INIT;
  std::optional<DocumentRevision> revision;
  std::optional<std::uint64_t> extent, total;
  std::vector<CsvCheckpoint> checkpoints;
  std::unique_ptr<CsvWork> work;
  std::optional<CsvReadProgress> completed;

  CsvFileState(SourceCredit metadata, TextFileSource source, std::uint64_t sourceEpoch, CsvFileOptions limits)
      : metadataCredit(std::move(metadata)), text(std::move(source)), root(text.source()->budget()), options(limits),
        epoch(sourceEpoch), uiThread(std::this_thread::get_id()) {
    checkpoints.reserve(options.maxCheckpoints);
    checkpoints.push_back({});
  }

  CsvReadProgress progress(CsvReadState state) const {
    CsvReadProgress value;

    value.state = state;
    value.revision = revision.value_or(DocumentRevision{});
    value.sourceEpoch = epoch;
    value.navigationGeneration = work->request.generation;
    value.targetRecord = work->request.firstRecord;
    value.scannedByteOffset = work->scanned;
    value.byteExtent = extent;
    value.totalRecords = total;

    return value;
  }

  void begin(CsvWindowRequest request) {
    if (work && completed && completed->state == CsvReadState::READY &&
        request.firstRecord == completed->window->info().firstRecord + completed->window->rows().size()) {
      auto allowance = reserve(root, options.maxWindowBytes);

      work->startWindow(request, options, std::move(allowance));

      if (work->overflow) {
        auto first = std::move(*work->overflow);

        work->overflow.reset();
        work->append(std::move(first), options);
      }
    } else {
      const auto found = std::upper_bound(checkpoints.begin(), checkpoints.end(), request.firstRecord,
                                          [](std::uint64_t ordinal, const CsvCheckpoint &entry) {
                                            return ordinal < entry.ordinal;
                                          });

      const auto &start = found == checkpoints.begin() ? checkpoints.front() : *std::prev(found);
      auto parserCredit = reserve(root, options.parserBytes);
      auto next = std::make_unique<CsvWork>(start, request, options, text.decoderOptions(), std::move(parserCredit));

      next->startWindow(request, options, reserve(root, options.maxWindowBytes));
      work = std::move(next);
    }
    completed.reset();
    latestGeneration = request.generation;
  }

  void remember(const std::optional<CsvCheckpoint> &candidate) {
    if (!candidate || !candidate->decoder || !candidate->ordinal || options.maxCheckpoints == 1)
      return;

    auto found = std::lower_bound(checkpoints.begin(), checkpoints.end(), candidate->ordinal,
                                  [](const CsvCheckpoint &entry, std::uint64_t ordinal) {
                                    return entry.ordinal < ordinal;
                                  });

    if (found != checkpoints.end() && found->ordinal == candidate->ordinal) {
      *found = *candidate;

      return;
    }

    if (checkpoints.size() == options.maxCheckpoints) {
      if (candidate->ordinal < checkpoints[1].ordinal)
        return;
      checkpoints.erase(checkpoints.begin() + 1);
      found = std::lower_bound(checkpoints.begin(), checkpoints.end(), candidate->ordinal,
                               [](const CsvCheckpoint &entry, std::uint64_t ordinal) {
                                 return entry.ordinal < ordinal;
                               });
    }
    checkpoints.insert(found, *candidate);
  }

  void emitted() {
    auto &scan = *work;

    if (!scan.emitted)
      return;

    if (scan.ordinal == std::numeric_limits<std::uint64_t>::max())
      reject(SourceError::POSITION_EXHAUSTED, "CSV record identity overflow");

    CsvFileRecord record{scan.ordinal++, scan.recordStart, std::move(*scan.emitted)};

    scan.emitted.reset();

    if (record.ordinal >= scan.request.firstRecord)
      scan.append(std::move(record), options);
    scan.atRecordStart = true;
  }

  void consumeScalar() {
    auto &scan = *work;
    const auto scalar = *scan.scalar;
    const auto end = scalarEnd(scalar);
    std::array<std::uint8_t, 4> encoded{};
    const auto bytes = utf8(scalar.scalar, encoded);

    if (scan.awaitingLf) {
      scan.awaitingLf = false;

      if (scalar.scalar == U'\n') {
        scan.parser.feed(std::span(encoded.data(), bytes));
        scan.recordStart = end;
        scan.scanned = end;
        scan.scalar.reset();
        scan.boundary = CsvCheckpoint{scan.ordinal, end, scan.decoder.checkpoint()};

        return;
      }
      scan.recordStart = scalar.byteOffset;
      scan.boundary = CsvCheckpoint{scan.ordinal, scalar.byteOffset, scan.scalarBefore};

      if (scan.full)
        return; // The already decoded first scalar belongs to the next window.
    }

    if (scan.full)
      return;

    if (scan.atRecordStart) {
      scan.recordStart = scalar.byteOffset;
      scan.atRecordStart = false;
    }
    scan.parser.feed(std::span(encoded.data(), bytes));
    const bool recordEnded = scan.emitted.has_value();
    emitted();
    scan.scanned = end;
    scan.scalar.reset();

    if (recordEnded) {
      scan.recordStart = end;
      scan.awaitingLf = scalar.scalar == U'\r';

      if (!scan.awaitingLf)
        scan.boundary = CsvCheckpoint{scan.ordinal, end, scan.decoder.checkpoint()};
    }
  }

  void finish() {
    auto &scan = *work;

    if (scan.parserDone)
      return;
    scan.awaitingLf = false;
    scan.parser.finish();
    emitted();
    scan.parserDone = true;
    scan.eof = true;
    scan.scanned = scan.inputOffset;
  }

  void decode(std::size_t &remaining) {
    auto &scan = *work;
    const auto available = scan.raw.bytes().subspan(scan.rawIndex);
    const auto count = std::min(available.size(), remaining);
    std::array<DecodedScalar, 1> output{};

    scan.scalarBefore = scan.decoder.checkpoint();

    const auto decoded = scan.decoder.feed(available.first(count), scan.inputOffset,
                                           scan.raw.finalEnd() && count == available.size(), output);

    if (decoded.status == DocumentDecodeStatus::MALFORMED ||
        decoded.status == DocumentDecodeStatus::ENCODING_UNRESOLVED ||
        decoded.status == DocumentDecodeStatus::INVALID_OFFSET ||
        decoded.status == DocumentDecodeStatus::UNSUPPORTED_POLICY) {
      throw Abort{{ErrorCode::INVALID_DOCUMENT, "Cannot strictly decode CSV source bytes", {}, decoded}};
    }

    if (scan.decoder.bomMismatch())
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "CSV encoding conflicts with the original BOM");

    if (decoded.inputConsumed > count || decoded.outputProduced > output.size())
      reject(SourceError::INVALID_REPLY, "CSV decoder returned invalid progress");
    scan.rawIndex += decoded.inputConsumed;
    scan.inputOffset += decoded.inputConsumed;
    remaining -= decoded.inputConsumed;

    if (decoded.outputProduced)
      scan.scalar = output[0];
    scan.decoderDone = decoded.status == DocumentDecodeStatus::DONE;

    if (!decoded.inputConsumed && !decoded.outputProduced && !scan.decoderDone)
      reject(SourceError::NO_PROGRESS, "CSV decoder could not advance its bounded input");
  }

  CsvReadProgress advance(DocumentReadBatch &batch, std::stop_token stop) {
    auto &scan = *work;
    auto remaining = options.workBytes;

    while (true) {
      if (stop.stop_requested())
        reject(SourceError::CANCELLED, "CSV window read cancelled");

      if (scan.scalar) {
        consumeScalar();

        if (scan.full && !scan.awaitingLf)
          break;

        continue;
      }

      if (scan.decoderDone) {
        finish();

        break;
      }

      if (scan.full && !scan.awaitingLf)
        break;

      if (!remaining)
        break;

      if (!scan.hasRaw) { // An empty final page is still a retained source page.
        const auto count = std::min(remaining, text.source()->maxPageBytes());
        auto page = batch.read({*revision, scan.inputOffset, count, scan.request.generation}, stop);

        if (!page)
          throw Abort{sourceFailure(page.error(), "Cannot read bounded CSV source window")};
        scan.raw = std::move(*page);
        scan.hasRaw = true;
        scan.rawIndex = 0;

        if (scan.raw.bytes().empty() && !scan.raw.finalEnd())
          reject(SourceError::NO_PROGRESS, "CSV source returned no bytes without definitive EOF");
      }
      decode(remaining);

      if (scan.rawIndex == scan.raw.bytes().size() && !scan.raw.finalEnd()) {
        scan.raw = {};
        scan.hasRaw = false;
      }
    }

    auto sealed = batch.seal(stop);

    if (!sealed)
      throw Abort{sourceFailure(sealed.error(), "Cannot seal CSV source window")};

    if (stop.stop_requested())
      reject(SourceError::CANCELLED, "CSV publication cancelled after source validation");
    remember(scan.boundary);

    if (scan.eof)
      total = scan.ordinal;

    if ((!scan.full || scan.awaitingLf) && !scan.eof)
      return progress(CsvReadState::PENDING);

    if (scan.rows.empty() && scan.eof && (scan.ordinal || scan.request.firstRecord)) {
      auto value = progress(CsvReadState::END);

      completed = value;

      return value;
    }

    CsvWindowInfo info{*revision,
                       epoch,
                       scan.request.generation,
                       scan.request.firstRecord,
                       scan.overflow ? scan.overflow->byteOffset : scan.recordStart,
                       scan.eof && !scan.overflow,
                       total};

    if (info.finalEnd)
      info.nextRecordOffset = scan.inputOffset;

    auto window =
      std::shared_ptr<const CsvWindow>(new CsvWindow(std::move(scan.windowCredit), root, info, std::move(scan.rows)));
    auto value = progress(CsvReadState::READY);

    value.window = std::move(window);
    completed = value;

    return value;
  }
};
} // namespace detail

CsvWindow::CsvWindow(SourceCredit credit, std::shared_ptr<SourceBudget> budget, CsvWindowInfo info,
                     std::vector<CsvFileRecord> rows)
    : credit_(std::move(credit)), budget_(std::move(budget)), info_(std::move(info)), rows_(std::move(rows)) {
}

std::span<const CsvFileRecord> CsvWindow::rows() const noexcept {
  return rows_;
}

const CsvWindowInfo &CsvWindow::info() const noexcept {
  return info_;
}

std::shared_ptr<SourceBudget> CsvWindow::budget() const noexcept {
  return budget_;
}

std::size_t CsvWindow::retainedBytes() const noexcept {
  return credit_.usage().bytes;
}

CsvFileReader::CsvFileReader(std::unique_ptr<detail::CsvFileState> state) : state_(std::move(state)) {
}

CsvFileReader::~CsvFileReader() = default;

std::shared_ptr<CsvFileReader> CsvFileReader::create(TextFileSource source, std::uint64_t sourceEpoch,
                                                     CsvFileOptions options) {
  if (!sourceEpoch || !options.maxRecords || options.maxRecords > MAX_WINDOW_RECORDS || !options.maxWindowBytes ||
      !options.maxWindowCells || !options.parserBytes || !options.workBytes || !options.maxCheckpoints ||
      !options.parser.maxFieldBytes || !options.parser.maxRecordBytes || !options.parser.maxColumns ||
      options.parser.maxColumns > options.maxWindowCells ||
      (options.delimiter != DelimitedTextDelimiter::COMMA && options.delimiter != DelimitedTextDelimiter::TAB))
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid bounded CSV window/parser configuration");

  if (!source.source()->capabilities().seekable || !source.source()->capabilities().readSessions)
    throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "CSV window reading requires a seekable sealed-batch source");
  // Reserve conservatively for retained capacities and transient old/new growth
  // in the existing owning parser before it receives any input.
  const auto parserMinimum =
    addSize(WINDOW_METADATA_BYTES, addSize(multiplySize(options.parser.maxRecordBytes, 4),
                                           addSize(multiplySize(options.parser.maxColumns, 4 * sizeof(std::string)),
                                                   multiplySize(options.parser.maxFieldBytes, 2))));

  const auto windowMinimum = addSize(WINDOW_METADATA_BYTES, multiplySize(options.maxRecords, sizeof(CsvFileRecord)));

  if (options.parserBytes < parserMinimum || options.maxWindowBytes < windowMinimum)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT,
                      "CSV parser/window reservation is smaller than its configured storage bounds");

  const auto metadataBytes =
    addSize(READER_METADATA_BYTES, multiplySize(options.maxCheckpoints, sizeof(detail::CsvCheckpoint)));

  auto credit = source.source()->budget()->reserve({.bytes = metadataBytes});

  if (!credit)
    throw TextFileSourceError(ErrorCode::LIMIT_EXCEEDED, "Cannot reserve CSV reader/index metadata",
                              DocumentError{credit.error()});
  auto state = std::make_unique<detail::CsvFileState>(std::move(*credit), std::move(source), sourceEpoch, options);

  return std::shared_ptr<CsvFileReader>(new CsvFileReader(std::move(state)));
}

std::expected<CsvReadProgress, CsvReadFailure> CsvFileReader::advance(CsvWindowRequest request, std::stop_token stop) {
  auto &state = *state_;

  if (std::this_thread::get_id() == state.uiThread)
    return std::unexpected(sourceFailure(DocumentError{SourceError::WRONG_THREAD}, "CSV reading belongs on a worker"));

  if (state.active.test_and_set())
    return std::unexpected(sourceFailure(DocumentError{SourceError::WOULD_BLOCK}, "A CSV read job is already active"));

  struct Release {
    std::atomic_flag &active;

    ~Release() {
      active.clear();
    }
  } release{state.active};

  if (!request.generation || request.firstRecord == std::numeric_limits<std::uint64_t>::max())
    return std::unexpected(sourceFailure(DocumentError{SourceError::INVALID_ARGUMENT}, "Invalid CSV window request"));

  if (request.generation < state.latestGeneration)
    return std::unexpected(sourceFailure(DocumentError{SourceError::CANCELLED}, "Retired CSV navigation generation"));

  if (state.latestRequest && request.generation == state.latestGeneration && request != *state.latestRequest)
    return std::unexpected(
      sourceFailure(DocumentError{SourceError::INVALID_ARGUMENT}, "CSV generation reused for another request"));
  try {
    state.latestGeneration = request.generation;
    state.latestRequest = request;

    if (stop.stop_requested())
      reject(SourceError::CANCELLED, "CSV window request cancelled");

    if (!state.work || state.work->request != request)
      state.begin(request);

    auto batch = DocumentReadBatch::create(state.text.source(), stop);

    if (!batch)
      throw Abort{sourceFailure(batch.error(), "Cannot open sealed CSV source read")};

    const auto metadata = batch->metadata();

    if (state.revision && metadata.revision != *state.revision)
      reject(SourceError::REVISION_CHANGED, "CSV source changed; reopen it with a new source epoch");
    state.revision = metadata.revision;
    state.extent = metadata.byteExtent;

    if (state.completed) {
      auto sealed = batch->seal(stop);

      if (!sealed)
        throw Abort{sourceFailure(sealed.error(), "Cannot revalidate the completed CSV window")};

      if (stop.stop_requested())
        reject(SourceError::CANCELLED, "CSV publication cancelled after source validation");

      return *state.completed;
    }

    return state.advance(*batch, stop);
  } catch (const Abort &error) {
    state.work.reset();
    state.completed.reset();

    return std::unexpected(error.failure);
  } catch (const ReaderError &error) {
    state.work.reset();
    state.completed.reset();

    return std::unexpected(
      CsvReadFailure{error.code, std::string(error.what()).substr(0, MAX_DIAGNOSTIC_BYTES), {}, {}});
  } catch (const std::bad_alloc &) {
    state.work.reset();
    state.completed.reset();

    return std::unexpected(sourceFailure(DocumentError{SourceError::NO_MEMORY}, "CSV storage allocation failed"));
  }
}
} // namespace reader
