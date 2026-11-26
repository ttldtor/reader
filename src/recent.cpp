// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/recent.hpp"
#include "reader/position.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <fstream>
#include <new>
#include <pugixml.hpp>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#  define NOMINMAX
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace reader {
namespace {
constexpr std::size_t MAX_RECENT_BYTES = 64 * 1024;
constexpr std::size_t MAX_RECENT_ENTRIES = 100;
constexpr std::size_t MAX_PATH_BYTES = 32 * 1024;
constexpr std::size_t MAX_TITLE_BYTES = 4096;
constexpr unsigned TEMP_ATTEMPTS = 128;

[[noreturn]] void ioError(const char *message) {
  throw ReaderError(ErrorCode::IO_ERROR, message);
}

[[noreturn]] void invalid(const char *message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, message);
}

std::string utf8(const std::filesystem::path &path) {
  const auto bytes = path.generic_u8string();

  return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

bool validText(std::string_view text, std::size_t limit) {
  if (text.empty() || text.size() > limit) {
    return false;
  }

  for (std::size_t index = 0; index < text.size();) {
    const auto first = static_cast<unsigned char>(text[index++]);
    std::uint32_t scalar = first;
    std::uint32_t minimum{};
    unsigned rest{};

    if (first >= 0xc2 && first <= 0xdf) {
      scalar = first & 0x1f;
      minimum = 0x80;
      rest = 1;
    } else if (first >= 0xe0 && first <= 0xef) {
      scalar = first & 0xf;
      minimum = 0x800;
      rest = 2;
    } else if (first >= 0xf0 && first <= 0xf4) {
      scalar = first & 7;
      minimum = 0x10000;
      rest = 3;
    } else if (first >= 0x80) {
      return false;
    }

    if (rest > text.size() - index) {
      return false;
    }

    for (unsigned part = 0; part < rest; ++part) {
      const auto next = static_cast<unsigned char>(text[index++]);

      if ((next & 0xc0) != 0x80) {
        return false;
      }

      scalar = (scalar << 6) | (next & 0x3f);
    }

    if (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff) || scalar < 0x20 ||
        (scalar >= 0x7f && scalar <= 0x9f) || scalar == 0xfffe || scalar == 0xffff) {
      return false;
    }
  }

  return true;
}

bool validFormat(BookFormat value) {
  const auto ordinal = static_cast<int>(value);

  return ordinal >= static_cast<int>(BookFormat::FB2) && ordinal <= static_cast<int>(BookFormat::DJVU);
}

bool samePath(const std::filesystem::path &left, const std::filesystem::path &right) {
#ifdef _WIN32
  // XML stores generic separators; filesystem canonical paths use native separators.
  const auto a = left.generic_wstring();
  const auto b = right.generic_wstring();

  return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
         CSTR_EQUAL;
#else
  return left == right;
#endif
}

void atomicWrite(const std::filesystem::path &target, const std::string &data) {
#ifdef _WIN32
  std::filesystem::path temporary;
  HANDLE handle = INVALID_HANDLE_VALUE;

  for (unsigned attempt = 0; attempt < TEMP_ATTEMPTS; ++attempt) {
    static std::atomic<unsigned long long> sequence{};

    temporary = target;
    temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(sequence++);
    handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);

    if (handle != INVALID_HANDLE_VALUE) {
      break;
    }

    if (GetLastError() != ERROR_FILE_EXISTS) {
      ioError("Cannot create temporary recent-books file");
    }
  }

  if (handle == INVALID_HANDLE_VALUE) {
    ioError("Cannot allocate temporary recent-books file");
  }

  DWORD written{};
  bool complete = WriteFile(handle, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
                  written == data.size() && FlushFileBuffers(handle);

  complete = CloseHandle(handle) && complete;

  if (complete) {
    complete = MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  }

  if (!complete) {
    DeleteFileW(temporary.c_str());
    ioError("Cannot write or replace recent-books file");
  }
#else
  auto pattern = target.string() + ".tmp-XXXXXX";
  std::vector<char> name(pattern.begin(), pattern.end());

  name.push_back('\0');

  const int descriptor = mkstemp(name.data());

  if (descriptor < 0) {
    ioError("Cannot create temporary recent-books file");
  }

  std::size_t offset{};
  bool complete = true;

  while (offset < data.size()) {
    const auto count = write(descriptor, data.data() + offset, data.size() - offset);

    if (count < 0 && errno == EINTR) {
      continue;
    }

    if (count <= 0) {
      complete = false;

      break;
    }

    offset += static_cast<std::size_t>(count);
  }

  if (complete && fsync(descriptor) != 0) {
    complete = false;
  }

  if (close(descriptor) != 0) {
    complete = false;
  }

  if (complete && rename(name.data(), target.c_str()) != 0) {
    complete = false;
  }

  if (!complete) {
    unlink(name.data());
    ioError("Cannot write or replace recent-books file");
  }
#endif
}

std::string serialize(const std::vector<RecentBook> &books) {
  pugi::xml_document xml;
  auto root = xml.append_child("recent");

  if (!root || !root.append_attribute("version").set_value("1")) {
    ioError("Cannot allocate recent-books XML");
  }

  for (const auto &book : books) {
    auto node = root.append_child("book");
    const auto path = utf8(book.path);

    if (!node || !node.append_attribute("path").set_value(path.c_str()) ||
        !node.append_attribute("title").set_value(book.title.c_str()) ||
        !node.append_attribute("format").set_value(static_cast<int>(book.format))) {
      ioError("Cannot allocate recent-books XML");
    }
  }

  std::ostringstream output;

  output.exceptions(std::ios::badbit | std::ios::failbit);
  xml.save(output, "", pugi::format_raw, pugi::encoding_utf8);

  return output.str();
}
} // namespace

RecentStore::RecentStore(std::filesystem::path directory, std::size_t capacity)
    : directory_(PositionStore(std::move(directory)).directory()), capacity_(capacity) {
  if (capacity == 0 || capacity > MAX_RECENT_ENTRIES) {
    invalid("Recent-books capacity must be between 1 and 100");
  }
}

std::vector<RecentBook> RecentStore::load() const {
  const auto path = directory_ / "recent.xml";
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);

  if (error == std::errc::no_such_file_or_directory) {
    return {};
  }

  if (error) {
    ioError("Cannot inspect recent-books file");
  }

  if (size > MAX_RECENT_BYTES) {
    return {};
  }

  std::ifstream input(path, std::ios::binary);

  if (!input) {
    ioError("Cannot open recent-books file");
  }

  std::string data(static_cast<std::size_t>(size), '\0');

  input.read(data.data(), static_cast<std::streamsize>(size));

  if (input.bad()) {
    ioError("Cannot read recent-books file");
  }

  if (input.gcount() != static_cast<std::streamsize>(size)) {
    return {};
  }

  pugi::xml_document xml;

  const auto parsedXml = xml.load_buffer(data.data(), data.size());

  if (parsedXml.status == pugi::status_out_of_memory) {
    throw std::bad_alloc{};
  }

  if (!parsedXml) {
    return {};
  }

  const auto root = xml.child("recent");

  if (!root || std::string_view(root.attribute("version").value()) != "1" || root.next_sibling()) {
    return {};
  }

  std::vector<RecentBook> books;
  std::size_t entries{};

  for (const auto node : root.children()) {
    if (++entries > MAX_RECENT_ENTRIES || std::string_view(node.name()) != "book") {
      return {};
    }

    const std::string_view pathText = node.attribute("path").value();
    const std::string_view title = node.attribute("title").value();
    const std::string_view formatText = node.attribute("format").value();
    int ordinal{};
    const auto parsed = std::from_chars(formatText.data(), formatText.data() + formatText.size(), ordinal);

    if (!validText(pathText, MAX_PATH_BYTES) || !validText(title, MAX_TITLE_BYTES) || parsed.ec != std::errc{} ||
        parsed.ptr != formatText.data() + formatText.size() || !validFormat(static_cast<BookFormat>(ordinal))) {
      return {};
    }

    auto bookPath =
      std::filesystem::path(std::u8string(reinterpret_cast<const char8_t *>(pathText.data()), pathText.size()));

    if (!bookPath.is_absolute() || bookPath.lexically_normal() != bookPath) {
      return {};
    }

    if (std::ranges::any_of(books, [&](const RecentBook &book) {
          return samePath(book.path, bookPath);
        })) {
      return {};
    }

    books.push_back({std::move(bookPath), std::string(title), static_cast<BookFormat>(ordinal)});
  }

  if (books.size() > capacity_) {
    books.resize(capacity_);
  }

  return books;
}

void RecentStore::remember(const std::filesystem::path &book, std::string_view title, BookFormat format) const {
  std::error_code error;
  const auto canonical = std::filesystem::canonical(book, error);

  if (error) {
    ioError("Cannot resolve recent book path");
  }

  const auto pathText = utf8(canonical);
  const auto displayTitle = title.empty() ? utf8(canonical.filename()) : std::string(title);

  if (!validText(pathText, MAX_PATH_BYTES) || !validText(displayTitle, MAX_TITLE_BYTES) || !validFormat(format)) {
    invalid("Invalid recent-book metadata");
  }

  auto books = load();

  std::erase_if(books, [&](const RecentBook &entry) {
    return samePath(entry.path, canonical);
  });
  books.insert(books.begin(), {canonical, displayTitle, format});

  if (books.size() > capacity_) {
    books.resize(capacity_);
  }

  auto data = serialize(books);

  while (data.size() > MAX_RECENT_BYTES && books.size() > 1) {
    books.pop_back();
    data = serialize(books);
  }

  if (data.size() > MAX_RECENT_BYTES) {
    invalid("Recent-book metadata exceeds the configured file limit");
  }

  std::filesystem::create_directories(directory_, error);

  if (error) {
    ioError("Cannot create recent-books directory");
  }

  atomicWrite(directory_ / "recent.xml", data);
}
} // namespace reader
