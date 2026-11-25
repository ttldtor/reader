// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/document.hpp"
#include "source_probe.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <miniz.h>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace reader;
using namespace reader::formats;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

class Fixtures {
public:
  Fixtures()
      : path(fs::temp_directory_path() /
             ("reader-probe-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(path), "Cannot create private probe fixtures");
  }

  ~Fixtures() {
    std::error_code ignored;
    if (path.parent_path() == fs::temp_directory_path() && path.filename().string().starts_with("reader-probe-")) {
      fs::remove_all(path, ignored);
    }
  }

  fs::path path;
};

void zip(const fs::path &path, const std::vector<std::pair<std::string, std::string>> &entries) {
  mz_zip_archive archive{};
  check(mz_zip_writer_init_heap(&archive, 0, 0) != 0, "Cannot initialize original ZIP fixture");
  try {
    for (const auto &[name, bytes] : entries) {
      check(mz_zip_writer_add_mem(&archive, name.c_str(), bytes.data(), bytes.size(), MZ_BEST_SPEED) != 0,
            "Cannot write original ZIP member");
    }
    void *data{};
    std::size_t bytes{};
    check(mz_zip_writer_finalize_heap_archive(&archive, &data, &bytes) != 0, "Cannot finish original ZIP fixture");
    std::ofstream output(path, std::ios::binary);
    output.write(static_cast<const char *>(data), static_cast<std::streamsize>(bytes));
    mz_free(data);
    check(static_cast<bool>(output), "Cannot save original ZIP fixture");
  } catch (...) {
    mz_zip_writer_end(&archive);
    throw;
  }
  mz_zip_writer_end(&archive);
}

void limit(const fs::path &path, std::size_t entries, std::size_t bytes) {
  try {
    (void)detectSource(path, entries, bytes);
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::LIMIT_EXCEEDED, "Wrong probe limit error");
    return;
  }
  throw std::runtime_error("Probe did not enforce its configured limit");
}
} // namespace

int main(int argc, char **argv) {
  try {
    check(argc == 2, "Expected samples directory");
    const fs::path samples(argv[1]);
    Fixtures fixtures;
    const std::vector<std::pair<std::string, BookFormat>> books{{"fb2", BookFormat::FB2},   {"epub", BookFormat::EPUB},
                                                                {"mobi", BookFormat::MOBI}, {"rtf", BookFormat::RTF},
                                                                {"docx", BookFormat::DOCX}, {"odt", BookFormat::ODT}};
    for (const auto &[extension, format] : books) {
      const auto target = fixtures.path / fs::path(u8"переименованная-книга.cbz");
      fs::copy_file(samples / ("format-original." + extension), target, fs::copy_options::overwrite_existing);
      const auto document = loadBook(target);
      check(document.format == format && !document.blocks.empty(),
            "Strong book signature lost to misleading extension");
    }

    const auto comic = fixtures.path / "comic.epub";
    fs::copy_file(samples / "comic-demo.cbz", comic);
    check(detectSource(comic) == SourceFormat::ZIP_COMIC, "ZIP comic did not override EPUB extension");
    limit(comic, 1, PROBE_MAX_INDEX_BYTES);
    limit(comic, PROBE_MAX_ENTRIES, 1);
    limit(comic, 0, PROBE_MAX_INDEX_BYTES);

    const auto mixed = fixtures.path / "mixed.dat";
    zip(mixed, {{"image.png", "original pixels"}, {"book.fb2", "<FictionBook/>"}});
    check(detectSource(mixed) == SourceFormat::FB2_ZIP, "FB2 archive was mistaken for a comic");
    zip(mixed, {{"image.png", "original pixels"}, {"META-INF/container.xml", "<container/>"}});
    check(detectSource(mixed) == SourceFormat::EPUB, "EPUB with images was mistaken for a comic");
    zip(mixed,
        {{"image.png", "original pixels"}, {"[Content_Types].xml", "<Types/>"}, {"word/document.xml", "<document/>"}});
    check(detectSource(mixed) == SourceFormat::DOCX, "DOCX with images was mistaken for a comic");
    zip(mixed, {{"image.png", "original pixels"}, {"mimetype", "application/vnd.oasis.opendocument.text"}});
    check(detectSource(mixed) == SourceFormat::ODT, "ODT with images was mistaken for a comic");
    zip(mixed, {{"content.xml", "unrelated original content"}});
    check(detectSource(mixed) == SourceFormat::UNKNOWN, "Generic content.xml falsely selected ODT");
    zip(mixed, {{"image.png", "original pixels"}, {"mimetype", std::string(1024 * 1024, 'x')}});
    check(detectSource(mixed) == SourceFormat::ZIP_COMIC, "Large MIME member was not ignored without extraction");

    zip(mixed, {{"image.png", "original pixels"}, {"[Content_Types].xml", "<Types/>"}});
    check(detectSource(mixed) == SourceFormat::ZIP_PACKAGE, "Other OPC package became a comic");
    const auto text = fixtures.path / "ordinary.txt";
    {
      std::ofstream output(text);
      output << "<FictionBookkeeping>original text</FictionBookkeeping>";
    }
    check(detectSource(text) == SourceFormat::UNKNOWN, "FB2 tag prefix misclassified ordinary text");

    // File admission must precede ZIP work even when the marker itself is invalid.
    zip(mixed, {{"[Content_Types].xml", "invalid marker"}, {"word/document.xml", "<document/>"}});
    {
      std::ifstream input(mixed, std::ios::binary);
      std::string data((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
      const auto central = data.find(std::string("PK\x01\x02", 4));
      check(central != std::string::npos, "Missing original ZIP central header");
      data[central + 16] ^= 1; // Corrupt the CT member's CRC, leaving ZIP structure readable.
      input.close();
      std::ofstream output(mixed, std::ios::binary | std::ios::trunc);
      output.write(data.data(), static_cast<std::streamsize>(data.size()));
    }
    try {
      (void)detectSource(mixed);
      throw std::runtime_error("Corrupt package marker unexpectedly passed probing");
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::INVALID_DOCUMENT, "Corrupt marker probe failed for the wrong reason");
    }
    Limits inputLimit;
    inputLimit.maxFileBytes = 1;
    try {
      (void)loadBook(mixed, inputLimit);
      throw std::runtime_error("Source-size admission was ignored");
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::LIMIT_EXCEEDED, "Probe ran before caller file admission");
    }
    zip(mixed, {{"[Content_Types].xml", std::string(10000, 'x')}, {"word/document.xml", "<document/>"}});
    try {
      (void)detectSource(mixed, PROBE_MAX_ENTRIES, PROBE_MAX_INDEX_BYTES, 100);
      throw std::runtime_error("Expanded marker cap was ignored");
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::LIMIT_EXCEEDED, "Wrong expanded marker limit error");
    }

    const auto empty = fixtures.path / "empty";
    std::ofstream(empty).close();
    check(detectSource(empty) == SourceFormat::UNKNOWN, "Empty source has a fabricated strong signature");
    std::cout << "Source detection and renamed-book tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
