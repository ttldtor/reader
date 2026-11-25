// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/comic.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <miniz.h>
#include <stdexcept>
#include <string>
#include <utility>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <winioctl.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace reader;
using Member = std::pair<std::string, std::string>;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-comic-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create private comic fixture directory");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root.parent_path() == fs::temp_directory_path() && root.filename().string().starts_with("reader-comic-tests-"))
      fs::remove_all(root, ignored);
  }

  fs::path root;
};

void write(const fs::path &path, std::string_view bytes) {
  fs::create_directories(path.parent_path());

  std::ofstream output(path, std::ios::binary | std::ios::trunc);

  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  check(static_cast<bool>(output), "Fixture write failed");
}

void write(const fs::path &path, const std::vector<std::uint8_t> &bytes) {
  write(path, std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
}

std::vector<std::uint8_t> archive(const std::vector<Member> &members) {
  mz_zip_archive zip{};

  check(mz_zip_writer_init_heap(&zip, 0, 0), "Cannot initialize fixture ZIP");

  std::vector<std::string> wireNames;

  for (const auto &[name, bytes] : members) {
    check(name.size() >= 3 && wireNames.size() < 26, "Fixture member name is too short");

    std::string wireName(name.size(), 'Z');

    wireName[0] = 'Q';
    wireName[1] = static_cast<char>('A' + wireNames.size());
    wireNames.push_back(wireName);

    if (!mz_zip_writer_add_mem(&zip, wireName.c_str(), bytes.data(), bytes.size(), MZ_NO_COMPRESSION)) {
      const auto reason = std::string(mz_zip_get_error_string(mz_zip_get_last_error(&zip)));

      mz_zip_writer_end(&zip);
      throw std::runtime_error("Cannot write fixture ZIP member " + name + ": " + reason);
    }
  }

  void *data{};
  std::size_t size{};

  check(mz_zip_writer_finalize_heap_archive(&zip, &data, &size), "Cannot finish fixture ZIP");

  const auto *begin = static_cast<const std::uint8_t *>(data);
  std::vector<std::uint8_t> result(begin, begin + size);

  mz_free(data);
  mz_zip_writer_end(&zip);

  // Patch equal-length member names to cover metadata the writer correctly refuses to create.
  for (std::size_t index = 0; index < wireNames.size(); ++index) {
    auto at = result.begin();

    for (;;) {
      at = std::search(at, result.end(), wireNames[index].begin(), wireNames[index].end());

      if (at == result.end())
        break;

      std::copy(members[index].first.begin(), members[index].first.end(), at);
      at += static_cast<std::ptrdiff_t>(wireNames[index].size());
    }
  }

  return result;
}

std::string bytes(const std::vector<std::uint8_t> &value) {
  return {reinterpret_cast<const char *>(value.data()), value.size()};
}

std::string utf8(const fs::path &path) {
  const auto value = path.generic_u8string();

  return {reinterpret_cast<const char *>(value.data()), value.size()};
}

void expectError(const auto &operation, ErrorCode expected, const char *message) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == expected, error.what());

    return;
  }

  throw std::runtime_error(message);
}

std::size_t signature(const std::vector<std::uint8_t> &data, std::string_view marker) {
  const auto found = std::search(data.begin(), data.end(), marker.begin(), marker.end());

  check(found != data.end(), "Fixture ZIP marker is missing");

  return static_cast<std::size_t>(found - data.begin());
}

void put32(std::vector<std::uint8_t> &data, std::size_t at, std::uint32_t value) {
  for (unsigned byte = 0; byte != 4; ++byte)
    data[at + byte] = static_cast<std::uint8_t>(value >> (byte * 8));
}

std::uint32_t get32(const std::vector<std::uint8_t> &data, std::size_t at) {
  std::uint32_t value{};

  for (unsigned byte = 0; byte != 4; ++byte)
    value |= static_cast<std::uint32_t>(data[at + byte]) << (byte * 8);

  return value;
}

void archiveBasics(const fs::path &root) {
  const auto path = root / fs::path(u8"комикс.cbz");
  const auto unicode = utf8(fs::path(u8"страница2.PNG"));

  write(path, archive({{"10.JPG", "PAGE10"},
                       {"2.png", "PAGE2"},
                       {"02.png", "PAGE02"},
                       {"chapter10/1.bmp", "CHAPTER10"},
                       {"chapter2/10.gif", "CHAPTER2"},
                       {unicode, "UNICODE"},
                       {"notes.txt", "not a page"}}));

  const auto source = openComic(path);
  const auto pages = source->pages();

  check(source->kind() == ComicKind::CBZ && isComicPath(path), "CBZ detection failed");
  check(source->sourcePath() == fs::canonical(path) && !source->title().empty(), "Source metadata missing");
  check(pages.size() == 6, "Only supported raster suffixes should be indexed");
  check(pages[0].id == "2.png" && pages[1].id == "02.png" && pages[2].id == "10.JPG" &&
          pages[3].id == "chapter2/10.gif" && pages[4].id == "chapter10/1.bmp" && pages[5].id == unicode,
        "Natural ordering, nesting or UTF-8 identity was lost");
  check(pages[0].encodedBytes == 5 && bytes(source->readPage(0)) == "PAGE2", "CBZ payload differs");
  check(bytes(source->readPage(5)) == "UNICODE", "Unicode ZIP member payload differs");
  check(source->fingerprint() == openComic(path)->fingerprint(), "Unchanged index fingerprint differs");

  auto first = std::async(std::launch::async, [&] {
    return source->readPage(0);
  });

  auto second = std::async(std::launch::async, [&] {
    return source->readPage(4);
  });

  check(bytes(first.get()) == "PAGE2" && bytes(second.get()) == "CHAPTER10",
        "Concurrent page reads shared mutable archive state");
  expectError(
    [&] {
      (void)source->readPage(pages.size());
    },
    ErrorCode::INVALID_DOCUMENT, "Out-of-range comic index accepted");

  std::stop_source stopped;

  stopped.request_stop();
  expectError(
    [&] {
      (void)source->readPage(0, stopped.get_token());
    },
    ErrorCode::IO_ERROR, "Cancelled page read completed");

  write(path, "replacement archive");
  expectError(
    [&] {
      (void)source->readPage(0);
    },
    ErrorCode::IO_ERROR, "Changed archive was read using stale metadata");
}

void invalidArchives(const fs::path &root) {
  const auto path = root / "bad.cbz";

  for (const auto *name : {"../outside.png", "/absolute.png", "nested/../outside.png", "drive:c.png", "empty//name.png",
                           "dot./name.png"}) {
    write(path, archive({{name, "PAGE"}}));
    expectError(
      [&] {
        (void)openComic(path);
      },
      ErrorCode::INVALID_DOCUMENT, "Unsafe member path accepted");
  }

  for (const auto &members :
       {std::vector<Member>{{"A.png", "A"}, {"a.png", "B"}}, std::vector<Member>{{"a/b.png", "A"}, {"a\\b.png", "B"}},
        std::vector<Member>{{"same.png", "A"}, {"same.png", "B"}}}) {
    write(path, archive(members));
    expectError(
      [&] {
        (void)openComic(path);
      },
      ErrorCode::INVALID_DOCUMENT, "Ambiguous member names accepted");
  }

  write(path, archive({{std::string("\xc0\xaf") + ".png", "PAGE"}}));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::INVALID_DOCUMENT, "Invalid UTF-8 member accepted");
  write(path, archive({{"notes.txt", "No raster pages"}}));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::INVALID_DOCUMENT, "Page-less ZIP accepted");
  write(path, "not a ZIP");
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::INVALID_DOCUMENT, "Malformed ZIP accepted");

  auto encrypted = archive({{"page.png", "PAGE"}});
  const auto central = signature(encrypted, std::string_view("PK\1\2", 4));
  const auto local = signature(encrypted, std::string_view("PK\3\4", 4));

  encrypted[central + 8] |= 1;
  encrypted[local + 6] |= 1;
  write(path, encrypted);
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Encrypted comic page accepted");

  auto corrupt = archive({{"page.png", "UNIQUE_PAGE_PAYLOAD"}});
  const auto payload = signature(corrupt, "UNIQUE_PAGE_PAYLOAD");

  corrupt[payload] ^= 1;
  write(path, corrupt);

  const auto crcSource = openComic(path);

  expectError(
    [&] {
      (void)crcSource->readPage(0);
    },
    ErrorCode::INVALID_DOCUMENT, "Corrupt comic payload escaped CRC verification");
}

void bounds(const fs::path &root) {
  const auto path = root / "bounds.cbz";

  write(path, archive({{"a.png", "PAGE_A"}, {"b.jpg", "PAGE_B"}}));

  ComicLimits limits;

  limits.maxPages = 1;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Entry cap ignored");
  limits = {};
  limits.maxPageBytes = 3;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Page byte cap ignored");
  limits = {};
  limits.maxIndexBytes = 64;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Miniz metadata allocation exceeded its cap");
  limits = {};
  limits.maxArchiveBytes = 3;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Archive cap ignored");
  limits = {};
  limits.maxPages = 0;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Zero bounds accepted");
}

void folderBasics(const fs::path &root) {
  const auto folder = root / fs::path(u8"папка");

  write(folder / "10.png", "TEN");
  write(folder / "2.png", "TWO");
  write(folder / "nested" / "1.bmp", "NESTED");
  write(folder / "notes.txt", "Ignored");

  const auto source = openComic(folder);

  check(source->kind() == ComicKind::DIRECTORY && isComicPath(folder), "Folder detection failed");
  check(source->pages().size() == 3 && source->pages()[0].id == "2.png" && source->pages()[2].id == "nested/1.bmp",
        "Folder index order failed");
  check(bytes(source->readPage(1)) == "TEN", "Folder payload differs");
  check(!isComicPath(root / "book.epub"), "Ordinary book was classified as a comic");

  const auto fingerprint = source->fingerprint();

  write(folder / "1.png", "NEW_PAGE");
  check(openComic(folder)->fingerprint() != fingerprint, "Changed folder manifest kept its fingerprint");
  write(folder / "2.png", "CHANGED_PAGE_LENGTH");
  expectError(
    [&] {
      (void)source->readPage(0);
    },
    ErrorCode::IO_ERROR, "Changed folder page accepted");

  ComicLimits limits;

  limits.maxPages = 1;
  expectError(
    [&] {
      (void)openComic(folder, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Folder entry cap ignored");
  limits = {};
  limits.maxIndexBytes = 64;
  expectError(
    [&] {
      (void)openComic(folder, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Folder metadata cap ignored");

  const auto links = root / "links";

  fs::create_directory(links);

  std::error_code error;

  fs::create_directory_symlink(folder, links / "redirect", error);

  if (!error) {
    expectError(
      [&] {
        (void)openComic(links);
      },
      ErrorCode::INVALID_DOCUMENT, "Folder symlink was followed");
    expectError(
      [&] {
        (void)openComic(links / "redirect");
      },
      ErrorCode::INVALID_DOCUMENT, "Root folder symlink was followed");
  } else {
    std::cout << "SKIP symbolic-link fixture: " << error.message() << '\n';
  }
}

void folderPathBudget(const fs::path &root) {
  const auto folder = root / std::string(150, 'd');

  write(folder / "a.png", "A");
  write(folder / "b.png", "B");

  ComicLimits limits;

  limits.maxIndexBytes = 1200;
  expectError(
    [&] {
      (void)openComic(folder, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Full native page paths escaped the folder metadata budget");
}

void sparseArchive(const fs::path &root) {
  constexpr std::uint32_t PREFIX_BYTES = 128 * 1024 * 1024;

  const auto path = root / "sparse.cbz";
  auto data = archive({{"page.png", "SPARSE_PAGE"}});
  const auto central = signature(data, std::string_view("PK\1\2", 4));
  const auto end = signature(data, std::string_view("PK\5\6", 4));

  put32(data, central + 42, get32(data, central + 42) + PREFIX_BYTES);
  put32(data, end + 16, get32(data, end + 16) + PREFIX_BYTES);

  std::ofstream output(path, std::ios::binary);

  check(static_cast<bool>(output), "Cannot create sparse fixture");
#ifdef _WIN32
  const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

  check(handle != INVALID_HANDLE_VALUE, "Cannot open owned sparse fixture handle");

  DWORD returned{};

  const auto marked = DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);

  CloseHandle(handle);

  if (!marked) {
    output.close();
    fs::remove(path);
    std::cout << "SKIP sparse fixture: filesystem does not allow sparse marking\n";

    return;
  }
#endif
  output.seekp(PREFIX_BYTES);
  output.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
  output.close();

  ComicLimits limits;

  limits.maxIndexBytes = 64 * 1024;

  const auto source = openComic(path, limits);

  check(fs::file_size(path) > PREFIX_BYTES && source->pages().size() == 1 &&
          bytes(source->readPage(0)) == "SPARSE_PAGE",
        "Large archive did not support bounded file-backed page reading");
}
} // namespace

int main() {
  try {
    Fixtures fixture;

    archiveBasics(fixture.root);
    invalidArchives(fixture.root);
    bounds(fixture.root);
    folderBasics(fixture.root);
    folderPathBudget(fixture.root);
    sparseArchive(fixture.root);

    std::cout << "Comic source ordering, payloads, concurrency, bounds, malformed inputs and folders passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
