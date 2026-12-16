// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <reader/text_file.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <stop_token>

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

std::shared_ptr<SourceBudget> budget() {
  auto root = SourceBudget::create({.maxBytes = 16 * 1024 * 1024});
  check(root.has_value(), "Cannot create bounded text test root");
  return std::move(*root);
}

struct Directory {
  std::filesystem::path path;

  Directory() {
    path = std::filesystem::temp_directory_path() /
           ("reader-text-file-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(std::filesystem::create_directory(path), "Cannot create private text-file fixture directory");
  }

  ~Directory() {
    if (path.parent_path() == std::filesystem::temp_directory_path()) {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
  }
};

class GeneratedText final : public ByteDocumentProvider {
public:
  static constexpr std::string_view PATTERN = "Valid row 0123456789\n";
  static constexpr std::uint64_t EXTENT = (std::uint64_t{5} << 30) + 37;
  unsigned inspections{}, reads{};

  ByteDocumentCapabilities capabilities() const noexcept override {
    return {};
  }

  std::expected<ByteDocumentMetadata, DocumentError> metadata(std::stop_token stop) override {
    ++inspections;
    if (stop.stop_requested())
      return std::unexpected(DocumentError{SourceError::CANCELLED});
    return ByteDocumentMetadata{1, EXTENT};
  }

  std::expected<ByteReadResult, DocumentError> read(const ByteReadCommand &command, std::span<std::byte> destination,
                                                    std::stop_token stop) override {
    ++reads;
    if (stop.stop_requested())
      return std::unexpected(DocumentError{SourceError::CANCELLED});
    if (command.dataRevision != 1 || command.offset > EXTENT)
      return std::unexpected(DocumentError{SourceError::REVISION_CHANGED});
    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(destination.size(), EXTENT - command.offset));
    for (std::size_t index = 0; index < count; ++index)
      destination[index] = static_cast<std::byte>(PATTERN[(command.offset + index) % PATTERN.size()]);
    return ByteReadResult{count, command.offset + count == EXTENT};
  }
};

template <class F> void rejects(F operation, ErrorCode category) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == category, "Bounded text failure has the wrong category");
    return;
  }
  throw std::runtime_error("Unsupported bounded text configuration was accepted");
}

void coldAndLargeOffsets() {
  auto root = budget();
  const auto baseline = root->usage().bytes;
  auto provider = std::make_shared<GeneratedText>();
  DocumentBytePage retained;
  {
    auto file = TextFileSource::create(provider, root, {}, {.pageBytes = 4096});
    auto source = file.source();
    check(source->budget() == root && provider->inspections == 0 && provider->reads == 0,
          "Cold descriptor must share the root and perform no provider I/O");
    const auto wrongThread = source->inspect();
    check(!wrongThread && wrongThread.error().code == SourceError::WRONG_THREAD,
          "Raw source operations must reject the creating UI thread");
    const auto metadata = worker([&] {
      return source->inspect();
    });
    check(metadata && metadata->byteExtent == GeneratedText::EXTENT, "Large synthetic extent was narrowed");
    const auto offset = (std::uint64_t{4} << 30) + 123;
    auto page = worker([&] {
      return source->read({metadata->revision, offset, 4096, 9});
    });
    check(page && page->offset() == offset && page->generation() == 9 && page->bytes().size() == 4096,
          "Original offsets above 4 GiB must survive the descriptor/read path");
    for (std::size_t index = 0; index < page->bytes().size(); ++index)
      check(page->bytes()[index] ==
              static_cast<std::byte>(GeneratedText::PATTERN[(offset + index) % GeneratedText::PATTERN.size()]),
            "Large-offset bytes differ from the deterministic valid-text provider");
    retained = *page;
    auto tail = worker([&] {
      return source->read({metadata->revision, GeneratedText::EXTENT - 7, 4096, 10});
    });
    check(tail && tail->finalEnd() && tail->bytes().size() == 7, "Short final windows require exact EOF");
    std::stop_source cancelled;
    cancelled.request_stop();
    const auto stopped = worker([&] {
      return source->inspect(cancelled.get_token());
    });
    check(!stopped && stopped.error().code == SourceError::CANCELLED, "Cancelled inspection must not publish metadata");

    page = std::unexpected(DocumentError{SourceError::CLOSED});
    tail = std::unexpected(DocumentError{SourceError::CLOSED});
    const auto available = root->options().maxBytes - root->usage().bytes;
    auto pressure = root->reserve({.bytes = available});
    check(pressure.has_value(), "Cannot apply controlled shared-root pressure");
    const auto denied = worker([&] {
      return source->read({metadata->revision, offset, 4096, 11});
    });
    check(!denied && denied.error().code == SourceError::WOULD_BLOCK,
          "Bounded source must report shared-root pressure instead of allocating outside it");
  }
  check(!retained.bytes().empty() && root->usage().bytes > baseline,
        "A retained byte page must remain readable and charged after descriptor destruction");
  retained = {};
  check(root->usage().bytes == baseline, "Releasing the final page must return all descriptor/page credit");
}

void configuration() {
  auto root = budget();
  const auto baseline = root->usage().bytes;
  auto provider = std::make_shared<GeneratedText>();
  rejects(
    [&] {
      (void)TextFileSource::create(provider, root, {.textMode = TextMode::REFLOW});
    },
    ErrorCode::UNSUPPORTED_FORMAT);
  rejects(
    [&] {
      (void)TextFileSource::create(provider, root, {.textEncoding = TextEncoding::ISO_2022_JP});
    },
    ErrorCode::UNSUPPORTED_FORMAT);
  rejects(
    [&] {
      (void)TextFileSource::create(provider, root, {}, {.pageBytes = 65537});
    },
    ErrorCode::INVALID_DOCUMENT);
  check(provider->inspections == 0 && provider->reads == 0 && root->usage().bytes == baseline,
        "Rejected options must neither inspect input nor retain credit");
  {
    auto pressure = root->reserve({.bytes = root->options().maxBytes - root->usage().bytes});
    check(pressure.has_value(), "Cannot apply source-creation pressure");
    bool preserved{};
    try {
      (void)TextFileSource::create(provider, root);
    } catch (const TextFileSourceError &failure) {
      preserved = failure.code == ErrorCode::LIMIT_EXCEEDED && failure.cause.code == SourceError::WOULD_BLOCK;
    }
    check(preserved, "Cold admission failure must retain the exact SDK budget cause");
  }
  auto file = TextFileSource::create(provider, root, {.textEncoding = TextEncoding::UTF16_LE});
  DocumentDecoder decoder(file.decoderOptions());
  const std::array<std::byte, 8> bytes{std::byte{0xff}, std::byte{0xfe}, std::byte{0x41}, std::byte{0},
                                       std::byte{0},    std::byte{0},    std::byte{0x42}, std::byte{0}};
  std::array<DecodedScalar, 8> output{};
  const auto decoded = decoder.feed(bytes, 0, true, output);
  check(decoded.status == DocumentDecodeStatus::MALFORMED && decoded.errorOffset == 4 && decoded.errorLength == 2,
        "Reader policy must reject decoded UTF-16 NUL with its original interval, not reject ordinary zero bytes");
  const auto automatic = TextFileSource::create(provider, root);
  check(automatic.requestedEncoding() == TextEncoding::AUTO,
        "Cold AUTO policy must not be relabelled as complete UTF-8 validation");
}

void realFileAndSelection() {
  Directory directory;
  auto root = budget();
  const auto file = directory.path / "large.TXT";
  std::string chunk(64 * 1024, 'A');
  for (std::size_t index = 79; index < chunk.size(); index += 80)
    chunk[index] = '\n';
  {
    std::ofstream output(file, std::ios::binary);
    for (unsigned index = 0; index != 1025; ++index)
      output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    check(static_cast<bool>(output), "Cannot generate the original real large-text fixture");
  }
  check(isLargeTextFile(file), "Valid TXT above the existing 64 MiB threshold must select the bounded backend");
  const auto source = TextFileSource::file(file, root, {}, {.pageBytes = 4096}).source();
  const auto metadata = worker([&] {
    return source->inspect();
  });
  check(metadata && metadata->byteExtent == std::uint64_t{1025} * chunk.size(), "Real file extent mismatch");
  const auto offset = std::uint64_t{64} * 1024 * 1024 + 17;
  const auto page = worker([&] {
    return source->read({metadata->revision, offset, 4096, 1});
  });
  check(page && page->bytes().size() == 4096 && root->usage().bytes < 1024 * 1024,
        "Reading a real large file must retain only bounded source/page storage");
  for (std::size_t index = 0; index < page->bytes().size(); ++index)
    check(page->bytes()[index] == static_cast<std::byte>(chunk[(offset + index) % chunk.size()]),
          "Real large-file window differs from authored bytes");
  std::filesystem::resize_file(file, 8);
  const auto stale = worker([&] {
    return source->read({metadata->revision, offset, 4096, 2});
  });
  check(!stale, "Truncating a file must reject an old-revision read rather than manufacture EOF");
  const auto changed = worker([&] {
    return source->inspect();
  });
  check(changed && changed->byteExtent == 8 && changed->revision != metadata->revision,
        "Truncation must publish a new source revision and extent");
  check(page->bytes().size() == 4096, "A retained prior page must remain independently readable after source change");
  const auto changedAt = std::filesystem::last_write_time(file);
  std::ofstream(file, std::ios::binary | std::ios::trunc) << "BBBBBBBB";
  std::filesystem::last_write_time(file, changedAt + std::chrono::seconds(2));
  check(!worker([&] {
    return source->read({changed->revision, 0, 8, 3});
  }),
        "A same-size edit with changed identity metadata must reject the old revision");
  const auto edited = worker([&] {
    return source->inspect();
  });
  check(edited && edited->revision != changed->revision && edited->byteExtent == 8,
        "A same-size edit must advance the observed revision");
  std::filesystem::rename(file, directory.path / "previous.txt");
  std::ofstream(file, std::ios::binary) << "CCCCCCCC";
  check(!worker([&] {
    return source->read({edited->revision, 0, 8, 4});
  }),
        "Replacing the native file must reject the previous exact revision");
  const auto replaced = worker([&] {
    return source->inspect();
  });
  check(replaced && replaced->revision != edited->revision,
        "A native file replacement must advance the source revision");
  check(!isLargeTextFile(file), "Small TXT must remain on the existing eager path");
  const auto disguised = directory.path / "disguised.txt";
  std::ofstream(disguised, std::ios::binary) << "%PDF-1.7\n" << std::string(4096, 'x');
  check(!isLargeTextFile(disguised, 1), "Strong PDF signature must override a text extension");
  // Original valid stored ZIP with one note.txt member and a complete central directory.
  constexpr std::array<unsigned char, 135> GENERIC_ZIP{
    0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x5c, 0xb8, 0xc5, 0xa8,
    0xc7, 0x15, 0x00, 0x00, 0x00, 0x15, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x6e, 0x6f, 0x74, 0x65,
    0x2e, 0x74, 0x78, 0x74, 0x4f, 0x72, 0x69, 0x67, 0x69, 0x6e, 0x61, 0x6c, 0x20, 0x70, 0x6c, 0x61, 0x69,
    0x6e, 0x20, 0x74, 0x65, 0x78, 0x74, 0x2e, 0x0a, 0x50, 0x4b, 0x01, 0x02, 0x14, 0x00, 0x14, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x5c, 0xb8, 0xc5, 0xa8, 0xc7, 0x15, 0x00, 0x00, 0x00, 0x15, 0x00,
    0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x6e, 0x6f, 0x74, 0x65, 0x2e, 0x74, 0x78, 0x74, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x36, 0x00, 0x00, 0x00, 0x3b, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  const auto genericZip = directory.path / "generic-zip.txt";
  {
    std::ofstream output(genericZip, std::ios::binary);
    output.write(reinterpret_cast<const char *>(GENERIC_ZIP.data()), static_cast<std::streamsize>(GENERIC_ZIP.size()));
    check(static_cast<bool>(output), "Cannot write original generic ZIP fixture");
  }
  check(!isLargeTextFile(genericZip, 1), "An unclassified valid generic ZIP must not enter the plain-text route");
  for (const auto prefix :
       {std::string_view("PK\x03\x04", 4), std::string_view("PK\x05\x06", 4), std::string_view("PK\x07\x08", 4)}) {
    const auto brokenZip = directory.path / "broken-zip.text";
    {
      std::ofstream output(brokenZip, std::ios::binary);
      output.write(prefix.data(), static_cast<std::streamsize>(prefix.size()));
      check(static_cast<bool>(output), "Cannot write broken ZIP prefix fixture");
    }
    check(!isLargeTextFile(brokenZip, 1), "A broken strong ZIP signature must remain excluded from text reading");
  }
  const auto ordinaryPk = directory.path / "ordinary-pk.txt";
  std::ofstream(ordinaryPk) << "PK is ordinary text without a ZIP signature";
  check(isLargeTextFile(ordinaryPk, 1), "The ZIP veto must not reject an ordinary text prefix");
  const auto markup = directory.path / "markup.txt";
  std::ofstream(markup) << "<FictionBook><body/></FictionBook>";
  check(!isLargeTextFile(markup, 1), "Recognized book markup must not bypass eager container limits");
  check(!isLargeTextFile(directory.path / "missing.epub", 1), "Other formats must not enter bounded TXT selection");
  const auto sourcePath = directory.path / "source.CpP";
  std::ofstream(sourcePath) << "int main() { return 0; }\n";
  check(largeTextFileFormat(sourcePath, 1) == BookFormat::SOURCE, "Large source must retain classified format");
  check(!largeTextFileFormat(sourcePath), "Small source must retain eager syntax loading");
  check(boundedTextFileFormat(sourcePath) == BookFormat::SOURCE,
        "Source presentation must use the cold path even below the eager threshold");
  const auto emptySource = directory.path / "empty.d";
  std::ofstream(emptySource).close();
  check(boundedTextFileFormat(emptySource) == BookFormat::SOURCE,
        "Empty source must retain its source classification on the cold path");
  check(!boundedTextFileFormat(ordinaryPk), "Small ordinary TXT must retain the eager path");
  check(boundedTextFileFormat(ordinaryPk, 1) == BookFormat::TEXT, "Large TXT must retain bounded literal presentation");

  check(!isLargeTextFile(sourcePath, 1), "Existing TXT-only helper must not widen to source suffixes");

  const auto namedSource = directory.path / "CMakeLists.txt";
  std::ofstream(namedSource) << "project(bounded)\n";
  check(largeTextFileFormat(namedSource, 1) == BookFormat::SOURCE,
        "Explicit source filename must win over the generic TXT suffix");
  check(isLargeTextFile(namedSource, 1), "Existing TXT helper must retain its prior suffix behavior");
  check(largeTextFileFormat(ordinaryPk, 1) == BookFormat::TEXT, "Plain text must retain its own classified format");

  const auto boundedPrefix = directory.path / "bounded-prefix.txt";
  std::ofstream(boundedPrefix) << std::string(4096, ' ') << "<FictionBook><body/></FictionBook>";
  check(largeTextFileFormat(boundedPrefix, 1) == BookFormat::TEXT,
        "Bounded classification must not read beyond its 4 KiB signature prefix");

  const auto disguisedSource = directory.path / "renamed.cpp";
  std::filesystem::copy_file(markup, disguisedSource);
  check(!largeTextFileFormat(disguisedSource, 1), "Strong FB2 signature must win over source suffix");
  check(!boundedTextFileFormat(disguisedSource), "Small source suffix must not override a strong FB2 signature");

  std::filesystem::copy_file(ordinaryPk, disguisedSource, std::filesystem::copy_options::overwrite_existing);
  std::ofstream(disguisedSource, std::ios::binary | std::ios::trunc).write("PK\x03\x04", 4);
  check(!largeTextFileFormat(disguisedSource, 1), "Broken strong ZIP source must not enter bounded reading");
  check(!boundedTextFileFormat(disguisedSource), "Small malformed ZIP source must remain on the container path");

  auto missing = TextFileSource::file(directory.path / "missing.txt", root);
  check(!worker([&] {
    return missing.source()->inspect();
  }),
        "Missing file failure must remain deferred to the worker");
}
} // namespace

int main() {
  try {
    coldAndLargeOffsets();
    configuration();
    realFileAndSelection();
    std::cout << "Bounded text backend checks passed.\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
