// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "content_fixtures.hpp"
#include "reader_pdf/pdf.hpp"

#include <future>
#include <iostream>

namespace {
using namespace reader_pdf;
using namespace reader_pdf::test;
using Bytes = std::vector<std::uint8_t>;

void check(bool result, const char *message) {
  if (!result) {
    throw std::runtime_error(message);
  }
}

template <class Call> void rejects(ErrorCode code, Call call) {
  try {
    call();
  } catch (const Error &error) {
    check(error.code() == code, "Wrong failure category");

    return;
  }

  throw std::runtime_error("Expected a PDF error");
}

Bytes input(const std::string &text) {
  return {text.begin(), text.end()};
}

Bytes twoPages() {
  return input(classic({"<< /Type /Catalog /Pages 2 0 R >>",
                        "<< /Type /Pages /Count 2 /Kids [3 0 R 4 0 R] /MediaBox [0 0 120 90] "
                        "/Resources << /Font << /F 7 0 R >> >> >>",
                        "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>",
                        "<< /Type /Page /Parent 2 0 R /Contents 6 0 R >>",
                        streamBytes("BT /F 12 Tf 12 50 Td (First) Tj ET"),
                        streamBytes("page", "/Filter /FlateDecode"),
                        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"}));
}

void deferredContent() {
  unsigned calls{};
  const auto document = IndexedDocument::open(twoPages(), {}, {}, [&](auto, auto, auto) {
    ++calls;

    return Bytes{};
  });

  check(document.pages().size() == 2 && document.pageText(0) == "First" && !calls, "Index eagerly read content");
  rejects(ErrorCode::UNSUPPORTED, [&] { document.pageText(1); });
  rejects(ErrorCode::INVALID, [&] { document.pageText(2); });
  rejects(ErrorCode::UNSUPPORTED, [] { Document::open(twoPages()); });

  const Inflate expand = [&](auto bytes, auto limit, auto) {
    check(bytes.size() == 4 && limit >= 32, "Wrong deferred stream or output limit");
    ++calls;

    return input("BT /F 12 Tf 12 50 Td (Last) Tj ET");
  };
  const auto last = document.pageText(1, expand);
  check(last == "Last" && calls == 1, "Deferred content lost its text");

  std::stop_source stop;
  stop.request_stop();
  rejects(ErrorCode::CANCELLED, [&] { document.renderPage(1, 120, 90, expand, {}, {}, stop.get_token()); });
  check(calls == 1, "Cancelled render invoked inflater");

  auto replacement = IndexedDocument::open(twoPages());
  const auto image = replacement.renderPage(1, 120, 90, [&](auto bytes, auto limit, auto token) {
    replacement = IndexedDocument::open(input(mixed()));

    return expand(bytes, limit, token);
  });
  check(image.pixels == document.renderPage(1, 120, 90, expand).pixels, "Reentrant inflate invalidated the page");
  check(last == "Last" && document.pageText(0) == "First", "A later call invalidated previous content");
}

void isolation() {
  const auto source = input(mixed());
  const auto expected = Document::open(source).renderPage(0, 120, 90);
  auto document = IndexedDocument::open(source);
  const auto parallel = [document] { return document.renderPage(0, 120, 90); };
  auto first = std::async(std::launch::async, parallel);
  const auto second = parallel();

  check(first.get().pixels == expected.pixels && second.pixels == expected.pixels, "Concurrent page state leaked");

  const auto packedBytes = input(packed([](const auto &data) { return data; }, false));
  const auto page = document.renderPage(0, 120, 90, {}, {}, [&](std::size_t count) {
    check(count == expected.pixels.size(), "Wrong admission");
    document = IndexedDocument::open(packedBytes);
  });

  check(page.pixels == expected.pixels, "Reentrant admission invalidated the source");
  check(document.renderPage(0, 50, 40).pixels == Document::open(packedBytes).renderPage(0, 50, 40).pixels,
        "Indexed packed page changed");

  Limits limits;
  limits.maxFileBytes = source.size() - 1;
  rejects(ErrorCode::LIMIT, [&] { IndexedDocument::open(source, limits); });
  limits = {};
  limits.maxPages = 1;
  rejects(ErrorCode::LIMIT, [&] { IndexedDocument::open(twoPages(), limits); });
}
} // namespace

int main() {
  try {
    deferredContent();
    isolation();
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
