// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/position.hpp"
#include "position_codec.hpp"
#include "state_file.hpp"
#include "state_lease.hpp"
#include <algorithm>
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
#include <utility>
#ifdef _WIN32
#  define NOMINMAX
#  include <windows.h>
#else
#  include <cerrno>
#  include <fcntl.h>
#  include <sys/file.h>
#  include <unistd.h>
#endif

namespace reader {
namespace {
constexpr std::size_t MAX_STATE_BYTES = 64 * 1024;
constexpr std::size_t MAX_BLOCK = 1000000;

[[noreturn]] void ioError(const char *message) {
  throw ReaderError(ErrorCode::IO_ERROR, message);
}

using Identity = detail::PositionSource;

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

} // namespace

ReadingPosition migrateReadingPosition(ReadingPosition position, const Document &document) {
  const bool fb2 = document.format == BookFormat::FB2 || document.format == BookFormat::FB2_ZIP;
  const auto targetVersion = document.blockLayoutVersion;

  if (!detail::validReadingPosition(position) || targetVersion > FB2_BLOCK_LAYOUT_VERSION ||
      (targetVersion != 0 && !fb2) || position.blockLayoutVersion > FB2_BLOCK_LAYOUT_VERSION) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Unsupported saved block layout; reading position was preserved.");
  }

  if (position.blockLayoutVersion == targetVersion) {
    if (targetVersion != 0 && position.anchor.block >= document.blocks.size()) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Saved block is outside its versioned document layout.");
    }

    return position;
  }

  if (!fb2 || position.blockLayoutVersion != 0 || targetVersion != FB2_BLOCK_LAYOUT_VERSION ||
      position.anchor.block >= document.legacyBlockIndices.size()) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Saved block layout cannot be migrated; position was preserved.");
  }

  std::optional<std::size_t> previous;

  for (const auto mapped : document.legacyBlockIndices) {
    if (mapped >= document.blocks.size() || mapped > MAX_BLOCK || (previous && mapped <= *previous)) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid legacy block map; reading position was preserved.");
    }

    previous = mapped;
  }

  position.anchor.block = document.legacyBlockIndices[position.anchor.block];
  position.blockLayoutVersion = targetVersion;

  return position;
}

PositionStore::PositionStore(std::filesystem::path directory)
    : directory_(directory.empty() ? defaultDirectory() : std::move(directory)) {
}

const std::filesystem::path &PositionStore::directory() const noexcept {
  return directory_;
}

static std::optional<ReadingPosition> loadIdentity(const std::filesystem::path &directory, const Identity *source) {
  auto path = statePath(directory, source->path);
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
  const auto parsed = xml.load_buffer(data.data(), data.size());
  auto root = xml.child("position");

  return detail::readPositionNode(root, source, static_cast<bool>(parsed));
}

static void saveIdentity(const std::filesystem::path &directory, const Identity *source,
                         const ReadingPosition &position) {
  if (!detail::validReadingPosition(position))
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid reading position");
  pugi::xml_document xml;

  auto root = xml.append_child("position");

  if (!root)
    ioError("Cannot allocate position XML");

  detail::writePositionNode(root, source, position);

  std::ostringstream output;
  output.exceptions(std::ios::badbit | std::ios::failbit);
  xml.save(output, "", pugi::format_raw, pugi::encoding_utf8);
  if (!output)
    ioError("Cannot serialize position XML");

  auto data = output.str();

  if (data.size() > MAX_STATE_BYTES)
    ioError("Position file exceeds size limit");
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error)
    ioError("Cannot create position directory");
  detail::atomicWrite(statePath(directory, source->path), data,
                      {"Cannot create temporary position file", "Cannot allocate temporary position file",
                       "Cannot write or replace position file"});
}

namespace {
using ManagedPositionLease = detail::StateFileLease;

bool samePosition(const ReadingPosition &left, const ReadingPosition &right) {
  return left.anchor.block == right.anchor.block && left.anchor.fraction == right.anchor.fraction &&
         left.alignment == right.alignment && left.columns == right.columns && left.images == right.images &&
         left.pageId == right.pageId && left.pageView.fit == right.pageView.fit &&
         left.pageView.zoomPercent == right.pageView.zoomPercent && left.pageView.offsetX == right.pageView.offsetX &&
         left.pageView.offsetY == right.pageView.offsetY && left.comicFingerprint == right.comicFingerprint &&
         left.textByteOffset == right.textByteOffset && left.sourceByteOffset == right.sourceByteOffset &&
         left.generatedImageFraction == right.generatedImageFraction &&
         left.blockLayoutVersion == right.blockLayoutVersion;
}

std::string managedKey(std::string_view catalogueId, std::uint64_t publicationId) {
  const bool validId = catalogueId.size() == 32 && std::ranges::all_of(catalogueId, [](char value) {
                         return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
                       });

  if (!validId || publicationId == 0) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid managed book identity");
  }

  return "library:" + std::string(catalogueId) + ":" + std::to_string(publicationId);
}
} // namespace

std::optional<ReadingPosition> PositionStore::load(const std::filesystem::path &book) const {
  auto source = identity(book);

  return source ? loadIdentity(directory_, &*source) : std::nullopt;
}

void PositionStore::save(const std::filesystem::path &book, const ReadingPosition &position) const {
  auto source = identity(book);

  if (!source) {
    ioError("Book does not exist");
  }

  saveIdentity(directory_, &*source, position);
}

std::optional<ReadingPosition> PositionStore::loadManaged(const std::filesystem::path &book,
                                                          std::string_view catalogueId, std::uint64_t publicationId,
                                                          std::span<const std::filesystem::path> legacyPaths) const {
  const auto key = managedKey(catalogueId, publicationId);
  auto source = identity(book);

  if (!source) {
    return std::nullopt;
  }

  auto legacy = *source;
  source->path = key;
  const auto stablePath = statePath(directory_, key);
  std::error_code error;
  const bool exists = std::filesystem::exists(stablePath, error);

  if (error) {
    ioError("Cannot inspect managed position file");
  }

  if (exists) {
    const ManagedPositionLease lease(stablePath);
    const auto current = identity(book);

    if (!current || current->size != source->size || current->modified != source->modified) {
      return std::nullopt;
    }

    return loadIdentity(directory_, &*source);
  }

  auto oldPosition = loadIdentity(directory_, &legacy);

  for (const auto &legacyPath : legacyPaths) {
    if (!legacyPath.is_absolute() || legacyPath.lexically_normal() != legacyPath) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid legacy book path");
    }

    const auto path = legacyPath.generic_u8string();
    legacy.path.assign(path.begin(), path.end());
    auto candidate = loadIdentity(directory_, &legacy);

    if (!candidate) {
      continue;
    }

    if (oldPosition && !samePosition(*oldPosition, *candidate)) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Conflicting legacy reading positions");
    }

    oldPosition = std::move(candidate);
  }

  if (!oldPosition) {
    return std::nullopt;
  }

  const ManagedPositionLease lease(stablePath);
  const bool createdByAnotherWriter = std::filesystem::exists(stablePath, error);

  if (error) {
    ioError("Cannot inspect managed position file");
  }

  const auto current = identity(book);

  if (!current || current->size != source->size || current->modified != source->modified) {
    return std::nullopt;
  }

  if (createdByAnotherWriter) {
    return loadIdentity(directory_, &*source);
  }

  saveIdentity(directory_, &*source, *oldPosition);

  return oldPosition;
}

static void saveManagedPosition(const std::filesystem::path &directory, const std::filesystem::path &book,
                                std::string_view catalogueId, std::uint64_t publicationId,
                                const ReadingPosition &position,
                                std::optional<std::pair<std::uintmax_t, std::int64_t>> expected) {
  const auto key = managedKey(catalogueId, publicationId);
  auto source = identity(book);

  if (!source) {
    ioError("Book does not exist");
  }

  if (expected && (source->size != expected->first || source->modified != expected->second)) {
    ioError("Book changed since it was opened; saved position was preserved. Refresh and reopen before moving it.");
  }

  if (!detail::validReadingPosition(position)) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid reading position");
  }

  source->path = key;
  std::error_code error;
  std::filesystem::create_directories(directory, error);

  if (error) {
    ioError("Cannot create position directory");
  }

  const ManagedPositionLease lease(statePath(directory, key));
  saveIdentity(directory, &*source, position);
}

void PositionStore::saveManaged(const std::filesystem::path &book, std::string_view catalogueId,
                                std::uint64_t publicationId, const ReadingPosition &position) const {
  saveManagedPosition(directory_, book, catalogueId, publicationId, position, {});
}

void PositionStore::saveManaged(const std::filesystem::path &book, std::string_view catalogueId,
                                std::uint64_t publicationId, const ReadingPosition &position,
                                std::uintmax_t expectedSize, std::int64_t expectedModified) const {
  saveManagedPosition(directory_, book, catalogueId, publicationId, position,
                      std::pair{expectedSize, expectedModified});
}
} // namespace reader
