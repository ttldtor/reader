// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "search_source.hpp"
#include <atomic>
#include <barrier>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#ifdef _MSC_VER
#  include <crtdbg.h>
#  include <cstdlib>
#endif

namespace {
using namespace reader;
using namespace portals;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <class F> void rejected(F operation, ErrorCode expected, const char *message) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == expected, message);

    return;
  }

  throw std::runtime_error(message);
}

Paragraph paragraph(std::initializer_list<std::string> parts, bool preformatted = false) {
  Paragraph result;

  result.preformatted = preformatted;

  for (const auto &part : parts) {
    Span span;

    span.text = part;
    result.spans.push_back(std::move(span));
  }

  return result;
}

std::shared_ptr<const Document> book() {
  auto result = std::make_shared<Document>();

  result->blocks.push_back(ImageBlock{"cover", "Not a paragraph"});
  result->blocks.push_back(paragraph({"hello", " world"}));
  result->blocks.push_back(paragraph({}));
  result->blocks.push_back(ImageBlock{"illustration", "Ignore image alternative"});
  result->blocks.push_back(paragraph({"a\t", "b\n", std::string("\x1b", 1), "c"}, true));

  return result;
}

void identityAndRanges() {
  auto source = makeBookSearchSource(book(), 17);

  check(source->revision() == 17 && source->rowCount() == 3, "revision or paragraph filtering mismatch");

  const auto all = source->read({0, 3});

  check(all.state == RangeState::READY && all.rows.size() == 3 && all.error.empty(), "descriptor read was not ready");
  check(all.rows[0].id == RowId{2, 1} && all.rows[1].id == RowId{3, 1} && all.rows[2].id == RowId{5, 1},
        "row IDs lost block identity");
  check(all.rows[2].value.blockIndex() == 4, "descriptor block index mismatch");

  const auto tail = source->read({1, 2});

  check(tail.rows.data() == all.rows.data() + 1, "overlapping reads did not share immutable descriptors");
  check(source->read({3, 0}).state == RangeState::READY, "empty end range rejected");
  check(source->read({4, 0}).state == RangeState::FAILED, "out-of-bounds empty range accepted");
  check(source->read({2, 2}).state == RangeState::FAILED, "out-of-bounds range accepted");
  check(source->read({std::numeric_limits<std::uint64_t>::max(), 1}).state == RangeState::FAILED,
        "overflow range accepted");

  const auto found = source->locateRow({5, 1});

  check(found.state == RowLookupState::FOUND && found.index == 2, "indexed row lookup failed");

  for (const auto id : {RowId{}, RowId{5, 0}, RowId{5, 2}, RowId{1, 1}, RowId{4, 1}, RowId{99, 1}}) {
    check(source->locateRow(id).state == RowLookupState::NOT_FOUND, "missing/image/stale identity found");
  }

  const BookSearchProjection projection;

  check(projection(all.rows[0].value) == "hello world", "prose canonical projection mismatch");
  check(projection(all.rows[1].value).empty(), "empty paragraph lost");
  check(projection(all.rows[2].value) == "a\tb\n c", "preformatted sanitizer separators mismatch");
  check(projection(BookSearchRow{}).empty(), "default descriptor not empty");
}

void ownershipAndConcurrency() {
  auto document = book();
  std::weak_ptr<const Document> lifetime = document;
  auto source = makeBookSearchSource(document, 21);

  document.reset();
  check(!lifetime.expired(), "snapshot did not retain document");

  constexpr std::size_t WORKERS = 8;
  std::barrier start(static_cast<std::ptrdiff_t>(WORKERS));
  std::atomic<bool> failed{};
  std::vector<std::jthread> workers;

  for (std::size_t index = 0; index < WORKERS; ++index) {
    workers.emplace_back([&, source] {
      start.arrive_and_wait();

      try {
        const BookSearchProjection projection;

        for (unsigned repeat = 0; repeat < 100; ++repeat) {
          const auto rows = source->read({0, 3});

          if (rows.state != RangeState::READY || projection(rows.rows[0].value) != "hello world" ||
              projection(rows.rows[2].value) != "a\tb\n c" || source->locateRow({3, 1}).index != 1) {
            failed = true;
          }
        }
      } catch (...) {
        failed = true;
      }
    });
  }

  workers.clear();
  check(!failed, "concurrent cold-cache projection/read failed");

  auto range = ModelRange<BookSearchRow>::read(source, {0, 1}, 1);

  check(range.has_value(), "public pinned range rejected source");

  const BookSearchProjection projection;

  auto copiedRow = range->rows().front().value;
  const auto borrowed = projection(copiedRow);
  const auto *address = borrowed.data();

  source.reset();
  range = ModelRange<BookSearchRow>{};
  check(!lifetime.expired() && borrowed == "hello world", "copied descriptor did not retain canonical text");
  check(projection(copiedRow).data() == address, "cache changed projection address");

  std::jthread destroyOnWorker([row = std::move(copiedRow)] {
  });

  destroyOnWorker.join();
  check(lifetime.expired(), "final worker owner failed to release document");
}

void admissionAndEmptySources() {
  auto empty = makeBookSearchSource({}, 1);

  check(empty->rowCount() == 0 && empty->read({0, 0}).state == RangeState::READY, "null book not empty source");

  auto images = std::make_shared<Document>();

  images->blocks.push_back(ImageBlock{"image", "Alternative text is not searchable paragraph text"});
  check(makeBookSearchSource(images, 2)->rowCount() == 0, "image-only book produced source rows");

  rejected(
    [] {
      makeBookSearchSource({}, 0);
    },
    ErrorCode::INVALID_DOCUMENT, "zero revision accepted");

  BookSearchOptions limits;

  limits.maxSourceRows = 2;
  rejected(
    [&] {
      makeBookSearchSource(book(), 3, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "row budget silently truncated source");

  limits = {};
  limits.maxRowBytes = 10;
  rejected(
    [&] {
      makeBookSearchSource(book(), 4, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "multi-span paragraph byte cap not prechecked");

  limits = {};
  limits.maxRowBytes = 11;
  check(makeBookSearchSource(book(), 5, limits)->rowCount() == 3, "exact raw-byte boundary rejected");

  limits.maxRowBytes = 0;
  rejected(
    [&] {
      makeBookSearchSource({}, 6, limits);
    },
    ErrorCode::INVALID_DOCUMENT, "zero byte budget accepted");

  auto invalid = std::make_shared<Document>();

  invalid->blocks.push_back(paragraph({std::string("\xff", 1)}));

  const auto lazy = makeBookSearchSource(invalid, 7);
  const auto rows = lazy->read({0, 1});

  check(rows.state == RangeState::READY, "factory/read eagerly derived canonical text");
  rejected(
    [&] {
      BookSearchProjection{}(rows.rows.front().value);
    },
    ErrorCode::INVALID_DOCUMENT, "invalid canonical text silently omitted");
}
} // namespace

static_assert(std::is_same_v<std::invoke_result_t<const reader::BookSearchProjection &, const reader::BookSearchRow &>,
                             std::string_view>);

int main() {
#ifdef _MSC_VER
  _set_error_mode(_OUT_TO_STDERR);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif

  try {
    identityAndRanges();
    ownershipAndConcurrency();
    admissionAndEmptySources();
    std::cout << "Book search source tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
