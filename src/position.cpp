// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/position.hpp"
#include "state_file.hpp"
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
constexpr std::uint32_t MAX_GENERATED_IMAGE_FRACTION = 65536;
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
         (!position.sourceByteOffset || (!position.textByteOffset && position.pageId.empty())) &&
         (!position.generatedImageFraction ||
          (*position.generatedImageFraction <= MAX_GENERATED_IMAGE_FRACTION && !position.textByteOffset &&
           !position.sourceByteOffset && position.pageId.empty() && position.comicFingerprint == 0)) &&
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

} // namespace

ReadingPosition migrateReadingPosition(ReadingPosition position, const Document &document) {
  const bool fb2 = document.format == BookFormat::FB2 || document.format == BookFormat::FB2_ZIP;
  const auto targetVersion = document.blockLayoutVersion;

  if (!valid(position) || targetVersion > FB2_BLOCK_LAYOUT_VERSION || (targetVersion != 0 && !fb2) ||
      position.blockLayoutVersion > FB2_BLOCK_LAYOUT_VERSION) {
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
  const std::string_view version = root.attribute("version").value();
  const auto malformed = [&]() -> std::optional<ReadingPosition> {
    if (version == "6") {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT,
                        "Malformed version-six reading position; existing state was preserved.");
    }

    return std::nullopt;
  };

  if (!parsed)
    return malformed();

  if (!root ||
      (version != "1" && version != "2" && version != "3" && version != "4" && version != "5" && version != "6")) {
    return std::nullopt;
  }

  if (version == "6" && (!root.attribute("source") || !*root.attribute("source").value()))
    return malformed();

  if (source->path != root.attribute("source").value())
    return std::nullopt;

  std::uintmax_t savedSize{};
  decltype(source->modified) modified{};
  ReadingPosition position;
  int alignment{}, images{};

  // A valid fingerprint mismatch is stale state, not a malformed record to protect from reset.
  if (!parseNumber(root.attribute("size").value(), savedSize))
    return malformed();

  if (savedSize != source->size)
    return std::nullopt;

  if (!parseNumber(root.attribute("mtime").value(), modified))
    return malformed();

  if (modified != source->modified)
    return std::nullopt;

  if ((version == "6" && !root.attribute("page")) ||
      !parseNumber(root.attribute("block").value(), position.anchor.block) ||
      !parseNumber(root.attribute("fraction").value(), position.anchor.fraction) ||
      !parseNumber(root.attribute("alignment").value(), alignment) || alignment < 0 || alignment > 3 ||
      !parseNumber(root.attribute("columns").value(), position.columns) ||
      !parseNumber(root.attribute("images").value(), images) || (images != 0 && images != 1)) {
    return malformed();
  }

  if (version == "2" || version == "3" || version == "4" || version == "5" || version == "6") {
    int fit{};
    position.pageId = root.attribute("page").value();
    if (!parseNumber(root.attribute("fit").value(), fit) || fit < 0 || fit > 2 ||
        !parseNumber(root.attribute("zoom").value(), position.pageView.zoomPercent) ||
        !parseNumber(root.attribute("pan_x").value(), position.pageView.offsetX) ||
        !parseNumber(root.attribute("pan_y").value(), position.pageView.offsetY) ||
        !parseNumber(root.attribute("manifest").value(), position.comicFingerprint))
      return malformed();

    position.pageView.fit = static_cast<PageFit>(fit);
  }

  if (version == "6") {
    if (!parseNumber(root.attribute("block_layout").value(), position.blockLayoutVersion) ||
        position.blockLayoutVersion == 0) {
      return malformed();
    }

    const std::string_view kind = root.attribute("position_kind").value();
    const bool text = kind == "text";
    const bool sourceByte = kind == "source";
    const bool generated = kind == "generated";

    if ((kind != "legacy" && !text && !sourceByte && !generated) ||
        text != static_cast<bool>(root.attribute("text_byte")) ||
        sourceByte != static_cast<bool>(root.attribute("source_byte")) ||
        generated != static_cast<bool>(root.attribute("generated_image_fraction"))) {
      return malformed();
    }

    if (text) {
      std::uint64_t offset{};

      if (!parseNumber(root.attribute("text_byte").value(), offset))
        return malformed();

      position.textByteOffset = offset;
    }

    if (sourceByte) {
      std::uint64_t offset{};

      if (!parseNumber(root.attribute("source_byte").value(), offset))
        return malformed();

      position.sourceByteOffset = offset;
    }

    if (generated) {
      std::uint32_t fraction{};

      if (!parseNumber(root.attribute("generated_image_fraction").value(), fraction))
        return malformed();

      position.generatedImageFraction = fraction;
    }
  } else {
    if (root.attribute("block_layout") || root.attribute("position_kind"))
      return std::nullopt;

    if (version == "3") {
      std::uint64_t offset{};

      if (!parseNumber(root.attribute("text_byte").value(), offset))
        return std::nullopt;

      position.textByteOffset = offset;
    }
    if (version == "4") {
      std::uint64_t offset{};

      if (root.attribute("text_byte") || !parseNumber(root.attribute("source_byte").value(), offset)) {
        return std::nullopt;
      }

      position.sourceByteOffset = offset;
    } else if (root.attribute("source_byte")) {
      return std::nullopt;
    }

    if (version == "5") {
      std::uint32_t fraction{};

      if (root.attribute("text_byte") || !parseNumber(root.attribute("generated_image_fraction").value(), fraction)) {
        return std::nullopt;
      }

      position.generatedImageFraction = fraction;
    } else if (root.attribute("generated_image_fraction")) {
      return std::nullopt;
    }
  }

  position.alignment = static_cast<Alignment>(alignment);
  position.images = images != 0;
  if (!valid(position))
    return malformed();

  return position;
}

static void saveIdentity(const std::filesystem::path &directory, const Identity *source,
                         const ReadingPosition &position) {
  if (!valid(position))
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid reading position");
  pugi::xml_document xml;

  auto root = xml.append_child("position");

  if (!root)
    ioError("Cannot allocate position XML");

  const auto attribute = [&](const char *name, const std::string &value) {
    auto item = root.append_attribute(name);

    if (!item || !item.set_value(value.c_str()))
      ioError("Cannot allocate position XML");
  };

  attribute("version", position.blockLayoutVersion       ? "6"
                       : position.generatedImageFraction ? "5"
                       : position.sourceByteOffset       ? "4"
                       : position.textByteOffset         ? "3"
                                                         : "2");
  if (position.blockLayoutVersion != 0) {
    attribute("block_layout", std::to_string(position.blockLayoutVersion));
    attribute("position_kind", position.generatedImageFraction ? "generated"
                               : position.sourceByteOffset     ? "source"
                               : position.textByteOffset       ? "text"
                                                               : "legacy");
  }

  if (position.generatedImageFraction) {
    attribute("generated_image_fraction", std::to_string(*position.generatedImageFraction));
  }
  if (position.sourceByteOffset) {
    attribute("source_byte", std::to_string(*position.sourceByteOffset));
  }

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
  std::filesystem::create_directories(directory, error);
  if (error)
    ioError("Cannot create position directory");
  detail::atomicWrite(statePath(directory, source->path), data,
                      {"Cannot create temporary position file", "Cannot allocate temporary position file",
                       "Cannot write or replace position file"});
}

namespace {
// Persistent sidecars ensure competing processes always lease the same file. Never unlink them.
class ManagedPositionLease {
public:
  explicit ManagedPositionLease(std::filesystem::path path) {
    path += ".lock";
#ifdef _WIN32
    handle_ =
      CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
      ioError("Cannot acquire managed position lease (busy or unavailable)");
    }
#else
    descriptor_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (descriptor_ < 0) {
      ioError("Cannot open managed position lease");
    }
    if (::flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
      ::close(descriptor_);
      descriptor_ = -1;
      ioError("Cannot acquire managed position lease (busy or unavailable)");
    }
#endif
  }

  ~ManagedPositionLease() noexcept {
#ifdef _WIN32
    if (handle_ != INVALID_HANDLE_VALUE) {
      CloseHandle(handle_);
    }
#else
    if (descriptor_ >= 0) {
      ::close(descriptor_);
    }
#endif
  }

  ManagedPositionLease(const ManagedPositionLease &) = delete;
  ManagedPositionLease &operator=(const ManagedPositionLease &) = delete;

private:
#ifdef _WIN32
  HANDLE handle_{INVALID_HANDLE_VALUE};
#else
  int descriptor_{-1};
#endif
};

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

  if (!valid(position)) {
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
