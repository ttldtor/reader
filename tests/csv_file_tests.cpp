// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <reader/csv_file.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <future>
#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace reader;
using namespace portals;

void check(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}

template <class F> auto worker(F operation) {
  return std::async(std::launch::async, std::move(operation)).get();
}

// Authored bytes and faults are controlled between serialized worker calls.
class TestSource final : public ByteDocumentProvider {
public:
  std::string bytes;
  std::uint64_t revision{1};
  std::optional<std::uint64_t> generatedExtent;
  std::size_t shortRead{std::numeric_limits<std::size_t>::max()};
  std::size_t reads{}, seals{}, bytesRead{}, largestRead{};
  bool failSeal{}, unknownExtent{};
  std::stop_source *cancelOnRead{};

  ByteDocumentCapabilities capabilities() const noexcept override {
    return {.seekable = true, .immutable = false, .readSessions = true};
  }

  std::uint64_t extent() const {
    return generatedExtent.value_or(bytes.size());
  }

  std::expected<ByteDocumentMetadata, DocumentError> metadata(std::stop_token stop) override {
    if (stop.stop_requested())
      return std::unexpected(DocumentError{SourceError::CANCELLED});

    return ByteDocumentMetadata{revision, unknownExtent ? std::nullopt : std::optional(extent())};
  }

  std::expected<ByteReadResult, DocumentError> read(const ByteReadCommand &command, std::span<std::byte> destination,
                                                    std::stop_token stop) override {
    if (stop.stop_requested())
      return std::unexpected(DocumentError{SourceError::CANCELLED});

    if (command.dataRevision != revision || command.offset > extent())
      return std::unexpected(DocumentError{SourceError::REVISION_CHANGED});

    const auto count = static_cast<std::size_t>(
      std::min<std::uint64_t>(std::min(destination.size(), shortRead), extent() - command.offset));

    for (std::size_t index = 0; index < count; ++index) {
      const auto offset = command.offset + index;
      destination[index] = static_cast<std::byte>(generatedExtent ? "a,b\n"[offset % 4] : bytes[offset]);
    }

    ++reads;
    bytesRead += count;
    largestRead = std::max(largestRead, destination.size());

    if (cancelOnRead)
      cancelOnRead->request_stop();

    return ByteReadResult{count, command.offset + count == extent()};
  }

  class Session final : public ByteDocumentReadSession {
  public:
    Session(TestSource &source, ByteDocumentMetadata metadata) : source_(source), metadata_(metadata) {
    }

    ByteDocumentMetadata metadata() const noexcept override {
      return metadata_;
    }

    std::expected<ByteReadResult, DocumentError> read(const ByteReadCommand &command, std::span<std::byte> destination,
                                                      std::stop_token stop) override {
      return source_.read(command, destination, stop);
    }

    std::expected<void, DocumentError> seal(std::stop_token stop) override {
      ++source_.seals;

      if (stop.stop_requested())
        return std::unexpected(DocumentError{SourceError::CANCELLED});

      if (source_.failSeal || metadata_.dataRevision != source_.revision)
        return std::unexpected(DocumentError{SourceError::REVISION_CHANGED});

      return {};
    }

  private:
    TestSource &source_;
    ByteDocumentMetadata metadata_;
  };

  std::expected<std::unique_ptr<ByteDocumentReadSession>, DocumentError>
  openReadSession(std::stop_token stop) override {
    auto info = metadata(stop);

    if (!info)
      return std::unexpected(info.error());

    return std::unique_ptr<ByteDocumentReadSession>(new Session(*this, *info));
  }
};

struct Fixture {
  std::shared_ptr<SourceBudget> root;
  std::shared_ptr<TestSource> provider{std::make_shared<TestSource>()};
  std::shared_ptr<CsvFileReader> reader;

  Fixture(std::string bytes, CsvFileOptions options = {}, LoadOptions load = {}, std::size_t pageBytes = 17) {
    auto budget = SourceBudget::create({.maxBytes = 32 * 1024 * 1024});
    check(budget.has_value(), "Cannot create test budget");
    root = *budget;
    provider->bytes = std::move(bytes);
    reader = CsvFileReader::create(TextFileSource::create(provider, root, load, {.pageBytes = pageBytes}), 7, options);
    check(provider->reads == 0 && provider->seals == 0, "CSV construction must be cold");
  }

  std::expected<CsvReadProgress, CsvReadFailure> step(CsvWindowRequest request, std::stop_token stop = {}) {
    return worker([&] {
      return reader->advance(request, stop);
    });
  }

  CsvReadProgress ready(CsvWindowRequest request) {
    for (unsigned attempt = 0; attempt < 100000; ++attempt) {
      auto result = step(request);

      if (!result)
        throw std::runtime_error(result.error().message);

      if (result->state != CsvReadState::PENDING)
        return *result;
    }

    throw std::runtime_error("CSV progress did not terminate for an authored finite fixture");
  }
};

void boundaries() {
  const std::string bytes = "\"a\r\nb\",\"x\"\"y\"\r\nz,\rQ,\n";

  for (std::size_t page = 1; page <= 7; ++page) {
    for (std::size_t quantum = 1; quantum <= 5; ++quantum) {
      Fixture fixture(bytes, {.maxRecords = 1, .workBytes = quantum}, {}, page);
      const std::array<std::uint64_t, 3> offsets{0, bytes.find("z,"), bytes.find("Q,")};

      for (std::uint64_t index = 0; index < 3; ++index) {
        auto value = fixture.ready({index, index + 1});
        check(value.state == CsvReadState::READY && value.window->rows().size() == 1, "One-row window lost a record");
        const auto &row = value.window->rows()[0];
        check(row.ordinal == index && row.byteOffset == offsets[index], "CSV global record coordinates changed");
        check(row.cells.size() == 2, "Empty trailing cell was lost");
        check(row.cells[0] == (index == 0 ? "a\r\nb" : index == 1 ? "z" : "Q"), "Quoted CRLF or raw field changed");
        check(row.cells[1] == (index == 0 ? "x\"y" : ""), "Escaped quote/trailing empty field changed");
        check(value.window->info().nextRecordOffset == (index < 2 ? offsets[index + 1] : bytes.size()),
              "READY next-record boundary points inside a CRLF terminator");
      }

      auto end = fixture.ready({3, 4});
      check(end.state == CsvReadState::END && end.totalRecords == 3, "EOF invented or lost a record");
      auto previous = fixture.ready({0, 5});
      check(previous.window->rows()[0].cells[0] == "a\r\nb", "Prev did not replay the real quoted record");
      check(fixture.provider->largestRead <= page, "Read exceeded source page allowance");
    }
  }
}

std::string encoded(std::u32string_view text, unsigned width, bool littleEndian) {
  std::string bytes;
  const auto append = [&](char32_t scalar) {
    for (unsigned index = 0; index < width; ++index) {
      const auto shift = 8 * (littleEndian ? index : width - index - 1);
      bytes.push_back(static_cast<char>((scalar >> shift) & 255));
    }
  };

  append(0xfeff);

  for (const auto scalar : text)
    append(scalar);

  return bytes;
}

void encodingsAndFailures() {
  const std::array<TextEncoding, 4> encodings{TextEncoding::UTF16_LE, TextEncoding::UTF16_BE, TextEncoding::UTF32_LE,
                                              TextEncoding::UTF32_BE};

  for (std::size_t index = 0; index < encodings.size(); ++index) {
    const unsigned width = index < 2 ? 2 : 4;
    auto bytes = encoded(U"я,z\r\nx,ю", width, index % 2 == 0);
    Fixture fixture(bytes, {.maxRecords = 1, .workBytes = 1}, {.textEncoding = encodings[index]}, 1);
    auto first = fixture.ready({0, 1});
    check(first.window->rows()[0].byteOffset == width && first.window->rows()[0].cells[0] == "я",
          "Unicode BOM/original offset or scalar text changed");
    auto next = fixture.ready({1, 2});
    check(next.window->rows()[0].byteOffset == 6 * width && next.window->rows()[0].cells[1] == "ю",
          "Unicode CRLF record offset or scalar tail changed");
    auto end = fixture.ready({2, 3});
    check(end.state == CsvReadState::END && end.totalRecords == 2, "Unicode EOF count is not exact");
  }

  Fixture tsv("a\t\"b\tc\"\n", {.delimiter = DelimitedTextDelimiter::TAB});
  check(tsv.ready({0, 1}).window->rows()[0].cells[1] == "b\tc", "Quoted TSV delimiter changed");
  Fixture legacy(std::string("\xff,x\n", 4), {}, {.textEncoding = TextEncoding::WINDOWS_1251});
  check(legacy.ready({0, 1}).window->rows()[0].cells[0] == "я", "Windows-1251 scalar decoding failed");
  Fixture western(std::string("\xe9,x\n", 4), {}, {.textEncoding = TextEncoding::WINDOWS_1252});
  check(western.ready({0, 1}).window->rows()[0].cells[0] == "é", "Windows-1252 scalar decoding failed");

  const std::array<std::string, 4> invalid{std::string("a,\0x", 4), std::string("a,\xff", 3), "\"unterminated",
                                           "a\"b,c"};

  for (const auto &bytes : invalid) {
    Fixture fixture(bytes);
    auto failure = fixture.step({0, 1});
    check(!failure && failure.error().code == ErrorCode::INVALID_DOCUMENT, "Invalid CSV/encoding was accepted");
  }

  Fixture nul(encoded(std::u32string_view(U"a,\0x", 4), 2, true), {}, {.textEncoding = TextEncoding::UTF16_LE});
  auto failure = nul.step({0, 1});
  check(!failure && failure.error().decodeCause && failure.error().decodeCause->errorOffset == 6,
        "Decoded NUL must retain its exact original-byte malformed interval");
}

void finiteEofAndReplay() {
  for (const auto &bytes : {std::string{}, std::string("\n"), std::string("a,b"), std::string("a,b\r")}) {
    Fixture fixture(bytes, {.maxRecords = 1});
    auto first = fixture.ready({0, 1});
    check(first.state == CsvReadState::READY, "Initial empty/finite window must be observable");
    check(first.window->rows().size() == (bytes.empty() ? 0 : 1),
          "Empty stream/trailing terminator created a false row");
    auto end = fixture.ready({1, 2});
    check(end.state == CsvReadState::END && end.totalRecords == (bytes.empty() ? 0 : 1), "Finite EOF count changed");
  }

  std::string bytes;

  for (unsigned index = 0; index < 100; ++index)
    bytes += std::to_string(index) + ",\"multiline\ncell\"\r\n";

  Fixture fixture(bytes, {.maxRecords = 2, .workBytes = 19, .maxCheckpoints = 2}, {}, 7);

  for (std::uint64_t index = 0; index < 100; index += 2)
    check(fixture.ready({index, index + 1}).window->rows()[0].ordinal == index,
          "Forward finite navigation lost its ordinal");

  auto first = fixture.ready({0, 102});
  check(first.window->rows()[0].cells[0] == "0", "Evicted Prev must replay from a retained proven checkpoint");
  auto middle = fixture.ready({43, 103});
  check(middle.window->rows()[0].cells[0] == "43", "Arbitrary record target used a physical-line index");
}

void publicationAndCredit() {
  Fixture fixture("a,b\nc,d\ne,f\n", {.maxRecords = 1});
  check(!fixture.reader->advance({0, 1}), "UI thread must not perform CSV source I/O");
  auto first = fixture.ready({0, 1});
  auto pinned = first.window;
  const auto oldUsage = fixture.root->usage().bytes;
  fixture.provider->failSeal = true;
  auto failed = fixture.step({1, 2});
  check(!failed && failed.error().sourceCause && failed.error().sourceCause->code == SourceError::REVISION_CHANGED,
        "A failed seal must reject provisional rows");
  check(pinned->rows()[0].cells[0] == "a", "Failed seal invalidated independently pinned old data");
  check(!fixture.step({2, 2}), "A failed generation must not be reusable for a different target");
  fixture.provider->failSeal = false;
  auto second = fixture.ready({1, 3});
  check(second.window->rows()[0].cells[0] == "c", "Failed-seal retry lost parser/replay state");
  check(fixture.root->usage().bytes >= oldUsage, "Old and new window credit must overlap while both are pinned");
  check(!fixture.step({0, 1}), "Retired generation must reject stale work");
  fixture.provider->revision = 2;
  check(!fixture.step({1, 3}), "Repeated completed request must revalidate the source revision");

  Fixture cancelled("a,b\nc,d\n", {.maxRecords = 1});
  std::stop_source stop;
  cancelled.provider->cancelOnRead = &stop;
  auto stopped = cancelled.step({0, 1}, stop.get_token());
  check(!stopped && stopped.error().sourceCause && stopped.error().sourceCause->code == SourceError::CANCELLED,
        "Cancelled source read published provisional data");
  cancelled.provider->cancelOnRead = nullptr;
  check(cancelled.ready({0, 2}).window->rows()[0].cells[0] == "a",
        "Cancellation retry failed to replay from a clean parser");

  auto root = fixture.root;
  first = {};
  second = {};
  fixture.reader.reset();
  check(root->usage().bytes >= pinned->retainedBytes(), "Window credit returned before its last pin");
  worker([owner = std::move(pinned)]() mutable {
    owner.reset();
  });
  check(root->usage().bytes == SourceBudget::ROOT_METADATA_BYTES,
        "Final window destruction leaked source/window credit");
}

void boundsAndLargeProgress() {
  Fixture overflow("a,b\nc,d\ne,f", {.parser = {65536, 262144, 3}, .maxRecords = 5, .maxWindowCells = 3});
  check(overflow.ready({0, 1}).window->rows().size() == 1,
        "Aggregate cell bound did not pause before the overflow record");
  check(overflow.ready({1, 2}).window->rows()[0].cells[0] == "c", "Overflow record was lost on NEXT");
  check(overflow.ready({2, 3}).window->rows()[0].cells[0] == "e", "EOF overflow record was lost on NEXT");

  Fixture tooLarge(std::string(200, 'x'), {.maxRecords = 1, .maxWindowBytes = 4200});
  auto failure = tooLarge.step({0, 1});

  while (failure && failure->state == CsvReadState::PENDING)
    failure = tooLarge.step({0, 1});

  check(!failure && failure.error().code == ErrorCode::LIMIT_EXCEEDED,
        "A record exceeding an empty window must fail, not pend forever");
  Fixture field("12345,x", {.parser = {4, 100, 8}});
  check(!field.step({0, 1}), "Parser field limit was not enforced");
  Fixture columns("a,b,c", {.parser = {10, 100, 2}});
  check(!columns.step({0, 1}), "Parser column limit was not enforced");

  Fixture pressure("a,b\nc,d\n", {.maxRecords = 1});
  auto old = pressure.ready({0, 1}).window;
  auto credit = pressure.root->reserve({.bytes = pressure.root->options().maxBytes - pressure.root->usage().bytes});
  check(credit.has_value(), "Cannot apply controlled budget pressure");
  check(!pressure.step({1, 2}) && old->rows()[0].cells[0] == "a", "Pressure must preserve the old immutable window");
  credit = std::unexpected(SourceError::CLOSED);
  check(pressure.ready({1, 3}).window->rows()[0].cells[0] == "c", "Pressure retry lost the requested record");

  Fixture huge("", {.workBytes = 31});
  huge.provider->generatedExtent = (std::uint64_t{5} << 30) + 37;
  auto pending = huge.step({(std::uint64_t{1} << 32) + 3, 1});
  check(pending && pending->state == CsvReadState::PENDING && !pending->window && !pending->totalRecords,
        "Far seek must report bounded replay, not an invented row count");
  check(pending->byteExtent == huge.provider->generatedExtent && huge.provider->bytesRead <= 31,
        "Large source extent narrowed or one quantum read beyond its work allowance");
  check(!huge.step({std::numeric_limits<std::uint64_t>::max(), 2}), "Unrepresentable RowId target was accepted");
}
} // namespace

int main() try {
  boundaries();
  encodingsAndFailures();
  finiteEofAndReplay();
  publicationAndCredit();
  boundsAndLargeProgress();
  std::cout << "CSV file windows: PASS\n";
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
