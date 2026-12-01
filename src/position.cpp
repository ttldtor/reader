// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/position.hpp"
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <limits>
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
constexpr std::size_t MAX_STATE_BYTES = 64 * 1024;
constexpr std::size_t MAX_BLOCK = 1000000;
constexpr int MIN_COLUMNS = 10;
constexpr int MAX_COLUMNS = 200;

[[noreturn]] void ioError(const char *message) {
  throw ReaderError(ErrorCode::IO_ERROR, message);
}

struct Identity {
  std::string path;
  std::uintmax_t size;
  std::filesystem::file_time_type::duration::rep modified;
};

std::optional<Identity> identity(const std::filesystem::path &book) {
  std::error_code error;
  auto canonical = std::filesystem::canonical(book, error);

  if (error == std::errc::no_such_file_or_directory)
    return std::nullopt;
  if (error)
    ioError("Cannot resolve book path");

  const auto directory = std::filesystem::is_directory(canonical, error);

  if (error)
    ioError("Cannot inspect book kind");

  auto size = directory ? std::uintmax_t{} : std::filesystem::file_size(canonical, error);

  if (error == std::errc::no_such_file_or_directory)
    return std::nullopt;
  if (error)
    ioError("Cannot determine book size");

  auto modified = std::filesystem::last_write_time(canonical, error);

  if (error == std::errc::no_such_file_or_directory)
    return std::nullopt;
  if (error)
    ioError("Cannot determine book modification time");

  auto utf8 = canonical.generic_u8string();

  return Identity{std::string(utf8.begin(), utf8.end()), size, modified.time_since_epoch().count()};
}

std::filesystem::path statePath(const std::filesystem::path &directory, const std::string &path) {
  std::uint64_t hash = 14695981039346656037ULL;
  for (unsigned char byte : path) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  }
  std::ostringstream name;
  name << std::hex << std::setfill('0') << std::setw(16) << hash << ".xml";

  return directory / name.str();
}

template <typename T> bool parseNumber(const char *text, T &value) {
  if (!text || !*text)
    return false;

  auto end = text + std::char_traits<char>::length(text);
  auto result = std::from_chars(text, end, value);

  return result.ec == std::errc{} && result.ptr == end;
}

bool valid(const ReadingPosition &position) {
  auto alignment = position.alignment;

  return position.anchor.block <= MAX_BLOCK && std::isfinite(position.anchor.fraction) &&
         position.anchor.fraction >= 0 && position.anchor.fraction <= 1 && position.pageId.size() <= 4096 &&
         position.pageView.zoomPercent >= 25 && position.pageView.zoomPercent <= 800 &&
         position.pageView.offsetX >= 0 && position.pageView.offsetY >= 0 && position.pageView.offsetX <= 131072 &&
         position.pageView.offsetY <= 131072 && (!position.textByteOffset || position.pageId.empty()) &&
         (position.pageView.fit == PageFit::PAGE || position.pageView.fit == PageFit::WIDTH ||
          position.pageView.fit == PageFit::ACTUAL) &&
         position.columns >= MIN_COLUMNS && position.columns <= MAX_COLUMNS &&
         (alignment == Alignment::LEFT || alignment == Alignment::CENTER || alignment == Alignment::RIGHT ||
          alignment == Alignment::JUSTIFY);
}

std::filesystem::path defaultDirectory() {
#ifdef _WIN32
  DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
  if (!size)
    ioError("LOCALAPPDATA is unavailable");
  std::wstring value(size, L'\0');
  DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), size);
  if (!length || length >= size)
    ioError("Cannot read LOCALAPPDATA");
  value.resize(length);

  return std::filesystem::path(value) / L"Reader" / L"positions";
#else
  if (const char *state = std::getenv("XDG_STATE_HOME"); state && *state && std::filesystem::path(state).is_absolute())
    return std::filesystem::path(state) / "Reader" / "positions";
  if (const char *home = std::getenv("HOME"); home && *home && std::filesystem::path(home).is_absolute())
    return std::filesystem::path(home) / ".local" / "state" / "Reader" / "positions";
  ioError("Cannot locate per-user state directory");
#endif
}

void atomicWrite(const std::filesystem::path &target, const std::string &data) {
#ifdef _WIN32
  std::filesystem::path temp;
  HANDLE handle = INVALID_HANDLE_VALUE;
  for (unsigned attempt = 0; attempt < 128; ++attempt) {
    static std::atomic<unsigned long long> sequence{};
    temp = target;
    temp += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(sequence++);
    handle = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE)
      break;
    if (GetLastError() != ERROR_FILE_EXISTS)
      ioError("Cannot create temporary position file");
  }
  if (handle == INVALID_HANDLE_VALUE)
    ioError("Cannot allocate temporary position file");
  DWORD written = 0;
  bool ok = WriteFile(handle, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
            written == data.size() && FlushFileBuffers(handle);
  ok = CloseHandle(handle) && ok;
  if (ok)
    ok = MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  if (!ok) {
    DeleteFileW(temp.c_str());
    ioError("Cannot write or replace position file");
  }
#else
  auto pattern = target.string() + ".tmp-XXXXXX";
  std::vector<char> name(pattern.begin(), pattern.end());
  name.push_back('\0');
  int fd = mkstemp(name.data());
  if (fd < 0)
    ioError("Cannot create temporary position file");
  std::size_t offset = 0;
  bool ok = true;
  while (offset < data.size()) {
    auto count = write(fd, data.data() + offset, data.size() - offset);

    if (count <= 0) {
      ok = false;

      break;
    }
    offset += static_cast<std::size_t>(count);
  }
  if (ok && fsync(fd) != 0)
    ok = false;
  if (close(fd) != 0)
    ok = false;
  if (ok && rename(name.data(), target.c_str()) != 0)
    ok = false;
  if (!ok) {
    unlink(name.data());
    ioError("Cannot write or replace position file");
  }
#endif
}
} // namespace

PositionStore::PositionStore(std::filesystem::path directory)
    : directory_(directory.empty() ? defaultDirectory() : std::move(directory)) {
}

const std::filesystem::path &PositionStore::directory() const noexcept {
  return directory_;
}

std::optional<ReadingPosition> PositionStore::load(const std::filesystem::path &book) const {
  auto source = identity(book);

  if (!source)
    return std::nullopt;

  auto path = statePath(directory_, source->path);
  std::error_code error;
  auto size = std::filesystem::file_size(path, error);

  if (error == std::errc::no_such_file_or_directory)
    return std::nullopt;
  if (error)
    ioError("Cannot inspect position file");
  if (size > MAX_STATE_BYTES)
    return std::nullopt;
  std::ifstream input(path, std::ios::binary);
  if (!input)
    ioError("Cannot open position file");
  std::string data(static_cast<std::size_t>(size), '\0');
  input.read(data.data(), static_cast<std::streamsize>(data.size()));
  if (input.bad())
    ioError("Cannot read position file");
  if (input.gcount() != static_cast<std::streamsize>(size))
    return std::nullopt;
  pugi::xml_document xml;
  if (!xml.load_buffer(data.data(), data.size()))
    return std::nullopt;

  auto root = xml.child("position");
  const std::string_view version = root.attribute("version").value();
  if (!root || (version != "1" && version != "2" && version != "3") || source->path != root.attribute("source").value())
    return std::nullopt;
  std::uintmax_t savedSize{};
  decltype(source->modified) modified{};
  ReadingPosition position;
  int alignment{}, images{};
  if (!parseNumber(root.attribute("size").value(), savedSize) || savedSize != source->size ||
      !parseNumber(root.attribute("mtime").value(), modified) || modified != source->modified ||
      !parseNumber(root.attribute("block").value(), position.anchor.block) ||
      !parseNumber(root.attribute("fraction").value(), position.anchor.fraction) ||
      !parseNumber(root.attribute("alignment").value(), alignment) || alignment < 0 || alignment > 3 ||
      !parseNumber(root.attribute("columns").value(), position.columns) ||
      !parseNumber(root.attribute("images").value(), images) || (images != 0 && images != 1))
    return std::nullopt;
  if (version == "2" || version == "3") {
    int fit{};
    position.pageId = root.attribute("page").value();
    if (!parseNumber(root.attribute("fit").value(), fit) || fit < 0 || fit > 2 ||
        !parseNumber(root.attribute("zoom").value(), position.pageView.zoomPercent) ||
        !parseNumber(root.attribute("pan_x").value(), position.pageView.offsetX) ||
        !parseNumber(root.attribute("pan_y").value(), position.pageView.offsetY) ||
        !parseNumber(root.attribute("manifest").value(), position.comicFingerprint))
      return std::nullopt;
    position.pageView.fit = static_cast<PageFit>(fit);
  }
  if (version == "3") {
    std::uint64_t offset{};

    if (!parseNumber(root.attribute("text_byte").value(), offset))
      return std::nullopt;

    position.textByteOffset = offset;
  }
  position.alignment = static_cast<Alignment>(alignment);
  position.images = images != 0;
  if (!valid(position))
    return std::nullopt;

  return position;
}

void PositionStore::save(const std::filesystem::path &book, const ReadingPosition &position) const {
  if (!valid(position))
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid reading position");

  auto source = identity(book);

  if (!source)
    ioError("Book does not exist");
  pugi::xml_document xml;

  auto root = xml.append_child("position");

  if (!root)
    ioError("Cannot allocate position XML");

  const auto attribute = [&](const char *name, const std::string &value) {
    auto item = root.append_attribute(name);

    if (!item || !item.set_value(value.c_str()))
      ioError("Cannot allocate position XML");
  };

  attribute("version", position.textByteOffset ? "3" : "2");
  if (position.textByteOffset)
    attribute("text_byte", std::to_string(*position.textByteOffset));
  attribute("source", source->path);
  attribute("size", std::to_string(source->size));
  attribute("mtime", std::to_string(source->modified));
  attribute("block", std::to_string(position.anchor.block));
  char fraction[64];

  auto result = std::to_chars(fraction, fraction + sizeof(fraction), position.anchor.fraction,
                              std::chars_format::general, std::numeric_limits<double>::max_digits10);

  if (result.ec != std::errc{})
    ioError("Cannot encode position fraction");
  attribute("fraction", std::string(fraction, result.ptr));
  attribute("alignment", std::to_string(static_cast<int>(position.alignment)));
  attribute("columns", std::to_string(position.columns));
  attribute("images", position.images ? "1" : "0");
  attribute("page", position.pageId);
  attribute("fit", std::to_string(static_cast<int>(position.pageView.fit)));
  attribute("zoom", std::to_string(position.pageView.zoomPercent));
  attribute("pan_x", std::to_string(position.pageView.offsetX));
  attribute("pan_y", std::to_string(position.pageView.offsetY));
  attribute("manifest", std::to_string(position.comicFingerprint));
  std::ostringstream output;
  output.exceptions(std::ios::badbit | std::ios::failbit);
  xml.save(output, "", pugi::format_raw, pugi::encoding_utf8);
  if (!output)
    ioError("Cannot serialize position XML");

  auto data = output.str();

  if (data.size() > MAX_STATE_BYTES)
    ioError("Position file exceeds size limit");
  std::error_code error;
  std::filesystem::create_directories(directory_, error);
  if (error)
    ioError("Cannot create position directory");
  atomicWrite(statePath(directory_, source->path), data);
}
} // namespace reader
