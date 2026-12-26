// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "library_file_operation.hpp"
#include "reader/document.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <sstream>
#include <system_error>
#include <utility>
#include <vector>
#ifdef _WIN32
#  define NOMINMAX
#  include <windows.h>
#else
#  include <cerrno>
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#  ifdef __linux__
#    include <sys/syscall.h>
#  elif defined(__APPLE__)
#    include <stdio.h>
#  endif
#endif

namespace reader::detail {
namespace {
[[noreturn]] void failure(std::string message) {
  throw ReaderError(ErrorCode::IO_ERROR, "Library: " + std::move(message));
}

void inspectComponents(const std::filesystem::path &path) {
  auto current = path.root_path();

  for (const auto &part : path.relative_path()) {
    current /= part;
    std::error_code error;
    const auto status = std::filesystem::symlink_status(current, error);

    if (error || std::filesystem::is_symlink(status)) {
      failure("Book operation path contains an inaccessible or symbolic-link component");
    }
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(current.c_str());

    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
      failure("Book operation path contains an inaccessible or reparse component");
    }
#endif
  }
}

#ifdef _WIN32
void validateWindowsLeaf(const std::filesystem::path &path) {
  const auto leaf = path.filename().native();
  if (leaf.empty() || leaf.back() == L'.' || leaf.back() == L' ' ||
      leaf.find_first_of(L"<>:\"/\\|?*") != std::wstring::npos || std::ranges::any_of(leaf, [](wchar_t value) {
        return value < 32;
      })) {
    failure("Book filename contains an alternate stream or unsupported Windows characters");
  }
  auto device = leaf.substr(0, leaf.find(L'.'));
  while (!device.empty() && device.back() == L' ')
    device.pop_back();
  const auto equal = [&](const wchar_t *name) {
    return CompareStringOrdinal(device.c_str(), -1, name, -1, TRUE) == CSTR_EQUAL;
  };
  const bool numberedDevice = device.size() == 4 &&
                              (CompareStringOrdinal(device.data(), 3, L"COM", 3, TRUE) == CSTR_EQUAL ||
                               CompareStringOrdinal(device.data(), 3, L"LPT", 3, TRUE) == CSTR_EQUAL) &&
                              ((device[3] >= L'1' && device[3] <= L'9') || device[3] == L'\u00b9' ||
                               device[3] == L'\u00b2' || device[3] == L'\u00b3');
  if (equal(L"CON") || equal(L"PRN") || equal(L"AUX") || equal(L"NUL") || equal(L"CONIN$") || equal(L"CONOUT$") ||
      numberedDevice) {
    failure("Windows device names cannot be used for book files");
  }
}

class Handle {
public:
  Handle() = default;

  explicit Handle(HANDLE value) : value_(value) {
  }

  ~Handle() {
    if (value_ != INVALID_HANDLE_VALUE)
      CloseHandle(value_);
  }

  Handle(const Handle &) = delete;
  Handle &operator=(const Handle &) = delete;

  Handle(Handle &&other) noexcept : value_(std::exchange(other.value_, INVALID_HANDLE_VALUE)) {
  }

  Handle &operator=(Handle &&other) noexcept {
    if (value_ != INVALID_HANDLE_VALUE)
      CloseHandle(value_);
    value_ = std::exchange(other.value_, INVALID_HANDLE_VALUE);
    return *this;
  }

  void checkedClose() {
    if (value_ != INVALID_HANDLE_VALUE) {
      if (!CloseHandle(value_))
        failure("Cannot confirm closing a book operation handle");
      value_ = INVALID_HANDLE_VALUE;
    }
  }

  HANDLE get() const noexcept {
    return value_;
  }

private:
  HANDLE value_{INVALID_HANDLE_VALUE};
};

Handle openHandle(const std::filesystem::path &path, bool directory, bool exclusive) {
  const DWORD access = directory   ? FILE_READ_ATTRIBUTES
                       : exclusive ? GENERIC_READ | GENERIC_WRITE | DELETE
                                   : FILE_READ_ATTRIBUTES;
  const DWORD share = exclusive ? (directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ)
                                : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
  Handle handle(CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr));

  if (handle.get() == INVALID_HANDLE_VALUE) {
    failure("Cannot acquire book operation handle (file may be locked), Windows error " +
            std::to_string(GetLastError()));
  }

  FILE_ATTRIBUTE_TAG_INFO attributes{};

  if (!GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
      (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
      static_cast<bool>(attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory) {
    failure("Book operation requires a regular file and ordinary directories");
  }

  return handle;
}

std::string nativeIdentity(HANDLE handle, bool directory, bool volumeOnly = false) {
  FILE_ID_INFO id{};

  if (!GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id))) {
    failure("Filesystem cannot provide a persistent book file identity");
  }

  std::ostringstream text;
  text << std::hex << id.VolumeSerialNumber;
  if (volumeOnly)
    return text.str();
  text << ':';
  for (auto byte : id.FileId.Identifier)
    text << static_cast<unsigned>(byte) << '.';
  if (!directory) {
    FILE_STANDARD_INFO standard{};
    FILE_BASIC_INFO basic{};
    if (!GetFileInformationByHandleEx(handle, FileStandardInfo, &standard, sizeof(standard)) ||
        !GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic))) {
      failure("Cannot inspect native book version");
    }
    text << ':' << standard.EndOfFile.QuadPart << ':' << basic.LastWriteTime.QuadPart;
  }
  return text.str();
}
#else
class Handle {
public:
  Handle() = default;

  explicit Handle(int value) : value_(value) {
  }

  ~Handle() {
    if (value_ >= 0)
      ::close(value_);
  }

  Handle(const Handle &) = delete;
  Handle &operator=(const Handle &) = delete;

  Handle(Handle &&other) noexcept : value_(std::exchange(other.value_, -1)) {
  }

  Handle &operator=(Handle &&other) noexcept {
    if (value_ >= 0)
      ::close(value_);
    value_ = std::exchange(other.value_, -1);
    return *this;
  }

  int get() const noexcept {
    return value_;
  }

private:
  int value_{-1};
};

Handle openHandle(const std::filesystem::path &path, bool directory, bool) {
  Handle handle(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | (directory ? O_DIRECTORY : 0)));
  struct stat status{};

  if (handle.get() < 0 || ::fstat(handle.get(), &status) != 0 ||
      (directory ? !S_ISDIR(status.st_mode) : !S_ISREG(status.st_mode))) {
    failure("Cannot acquire a regular book/parent handle: errno " + std::to_string(errno));
  }

  return handle;
}

std::string nativeIdentity(int handle, bool directory, bool volumeOnly = false) {
  struct stat status{};
  if (::fstat(handle, &status) != 0)
    failure("Cannot inspect native book identity");
  std::ostringstream text;
  text << std::hex << status.st_dev;
  if (volumeOnly)
    return text.str();
  text << ':' << status.st_ino;
  if (!directory) {
#  ifdef __APPLE__
    const auto modified = status.st_mtimespec;
#  else
    const auto modified = status.st_mtim;
#  endif
    text << ':' << status.st_size << ':' << modified.tv_sec << ':' << modified.tv_nsec;
  }
  return text.str();
}
#endif

bool missing(const std::filesystem::path &path) {
  std::error_code error;
  const auto status = std::filesystem::symlink_status(path, error);
  if (error == std::errc::no_such_file_or_directory || status.type() == std::filesystem::file_type::not_found)
    return true;
  if (error)
    failure("Cannot inspect book operation path: " + error.message());
  return false;
}
} // namespace

std::optional<std::string> libraryFileIdentity(const std::filesystem::path &path) {
  if (missing(path))
    return std::nullopt;
  inspectComponents(path);
  auto handle = openHandle(path, false, false);
  return nativeIdentity(handle.get(), false);
}

std::optional<std::string> libraryFileKey(const std::filesystem::path &path) {
  if (missing(path))
    return std::nullopt;
  inspectComponents(path);
  auto handle = openHandle(path, false, false);
  return nativeIdentity(handle.get(), true);
}

std::filesystem::path libraryMoveDestination(const std::filesystem::path &requested) {
  if (!requested.is_absolute() || requested.filename().empty() || requested.filename() == "." ||
      requested.filename() == ".." || requested.lexically_normal() != requested) {
    failure("Move destination must be an absolute file path without dot components");
  }
#ifdef _WIN32
  validateWindowsLeaf(requested);
#endif
  inspectComponents(requested.parent_path());
  std::error_code error;
  auto parent = std::filesystem::canonical(requested.parent_path(), error);
  if (error)
    failure("Move destination folder is unavailable");
  return parent / requested.filename();
}

bool libraryCaseOnlyRename(const std::filesystem::path &source, const std::filesystem::path &destination) {
#ifdef _WIN32
  const auto oldName = source.filename().native();
  const auto newName = destination.filename().native();
  std::error_code error;
  return oldName != newName && std::filesystem::equivalent(source.parent_path(), destination.parent_path(), error) &&
         !error && CompareStringOrdinal(oldName.c_str(), -1, newName.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
  (void)source;
  (void)destination;
  return false;
#endif
}

bool libraryExactFileName(const std::filesystem::path &path) {
#ifdef _WIN32
  WIN32_FIND_DATAW data{};
  const auto handle = FindFirstFileW(path.c_str(), &data);
  if (handle == INVALID_HANDLE_VALUE)
    return false;
  FindClose(handle);
  return path.filename().native() == data.cFileName;
#else
  std::error_code error;
  return std::filesystem::exists(path, error) && !error;
#endif
}

struct LibraryFileMove::Impl {
  std::filesystem::path source, destination;
  Handle sourceParent, destinationParent, file;
#ifdef _WIN32
  std::vector<Handle> ancestorHandles;

  void holdAncestors(const std::filesystem::path &directory) {
    constexpr std::size_t MAX_ANCESTOR_HANDLES = 512;
    auto current = directory.root_path();
    if (ancestorHandles.size() >= MAX_ANCESTOR_HANDLES) {
      failure("Book operation directory depth exceeds its handle budget");
    }
    ancestorHandles.push_back(openHandle(current, true, true));

    for (const auto &part : directory.relative_path()) {
      if (ancestorHandles.size() >= MAX_ANCESTOR_HANDLES) {
        failure("Book operation directory depth exceeds its handle budget");
      }
      current /= part;
      // Acquire root-to-leaf with no DELETE sharing. Each retained handle rejects
      // reparse points and prevents a normal ancestor rename/replacement until commit.
      ancestorHandles.push_back(openHandle(current, true, true));
    }
  }
#endif
  std::string sourceParentIdentity, destinationParentIdentity, token, key;
  bool differentVolume{};
  bool performed{};

  Impl(std::filesystem::path oldPath, std::filesystem::path newPath, bool allowCrossVolume = false,
       bool createNew = false)
      : source(std::move(oldPath)), destination(std::move(newPath)) {
    if (!source.is_absolute() || source.lexically_normal() != source)
      failure("Invalid source file path");
#ifdef _WIN32
    validateWindowsLeaf(source);
#endif
    inspectComponents(createNew ? source.parent_path() : source);
    destination = libraryMoveDestination(destination);
#ifdef _WIN32
    holdAncestors(source.parent_path());
    if (destination.parent_path() != source.parent_path()) {
      holdAncestors(destination.parent_path());
    }
#endif
    sourceParent = openHandle(source.parent_path(), true, true);
    destinationParent = openHandle(destination.parent_path(), true, true);
    if (createNew) {
#ifdef _WIN32
      file = Handle(CreateFileW(source.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr,
                                CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
      if (file.get() == INVALID_HANDLE_VALUE)
        failure("Cannot exclusively create a temporary book copy");
#else
      failure("Cross-volume book copies are not supported on this platform");
#endif
    } else {
      file = openHandle(source, false, true);
    }
    sourceParentIdentity = nativeIdentity(sourceParent.get(), true);
    destinationParentIdentity = nativeIdentity(destinationParent.get(), true);
    token = nativeIdentity(file.get(), false);
    key = nativeIdentity(file.get(), true);
    differentVolume = nativeIdentity(file.get(), false, true) != nativeIdentity(destinationParent.get(), true, true);
    if (differentVolume && !allowCrossVolume)
      failure("Only moves within one filesystem volume are supported");
    const auto existing = libraryFileIdentity(destination);
    if (source != destination && existing && !(libraryCaseOnlyRename(source, destination) && *existing == token)) {
      failure("Destination already exists; no file was overwritten");
    }
  }

  void checkParents() const {
    auto oldParent = openHandle(source.parent_path(), true, false);
    auto newParent = openHandle(destination.parent_path(), true, false);
    if (nativeIdentity(oldParent.get(), true) != sourceParentIdentity ||
        nativeIdentity(newParent.get(), true) != destinationParentIdentity) {
      failure("A book operation parent folder changed; pending operation needs recovery");
    }
  }
};

LibraryFileMove::LibraryFileMove(std::filesystem::path source, std::filesystem::path destination, bool allowCrossVolume)
    : impl_(std::make_unique<Impl>(std::move(source), std::move(destination), allowCrossVolume)) {
}

LibraryFileMove::~LibraryFileMove() = default;

const std::string &LibraryFileMove::identity() const noexcept {
  return impl_->token;
}

bool LibraryFileMove::hasMoved() const noexcept {
  return impl_->performed;
}

void LibraryFileMove::perform() {
  auto &state = *impl_;
  if (state.differentVolume)
    failure("A cross-volume move requires the journalled copy protocol");
  if (state.performed || state.source == state.destination)
    failure("Move was already performed or destination is unchanged");
  state.checkParents();
  if (libraryFileIdentity(state.source) != std::optional(state.token))
    failure("Source changed before move");
#ifdef _WIN32
  // The relative RootDirectory form returned ERROR_INVALID_PARAMETER on the
  // qualified Windows host. Use the documented absolute-name form while held
  // directory ancestors keep the ordinary source/target namespace stable.
  const auto filename = state.destination.native();
  const auto bytes = filename.size() * sizeof(wchar_t);
  if (bytes > std::numeric_limits<DWORD>::max())
    failure("Destination filename is too long");
  std::vector<std::byte> data(offsetof(FILE_RENAME_INFO, FileName) + bytes + sizeof(wchar_t));
  auto &rename = *reinterpret_cast<FILE_RENAME_INFO *>(data.data());
  rename.ReplaceIfExists = FALSE;
  rename.RootDirectory = nullptr;
  rename.FileNameLength = static_cast<DWORD>(bytes);
  std::memcpy(rename.FileName, filename.data(), bytes);
  if (!SetFileInformationByHandle(state.file.get(), FileRenameInfo, &rename, static_cast<DWORD>(data.size()))) {
    failure("Cannot rename book without replacing a destination, Windows error " + std::to_string(GetLastError()));
  }
  state.performed = true;
  if (!FlushFileBuffers(state.file.get()))
    failure("Book moved but filesystem synchronization failed; restart Reader to recover");
#else
  // POSIX has no rename-by-file-handle. Native no-replace protects the destination;
  // pre/post identity checks detect source-entry interference without deleting either file.
  int result = -1;
#  ifdef __linux__
  constexpr unsigned NO_REPLACE = 1;
  result = static_cast<int>(::syscall(SYS_renameat2, state.sourceParent.get(), state.source.filename().c_str(),
                                      state.destinationParent.get(), state.destination.filename().c_str(), NO_REPLACE));
#  elif defined(__APPLE__)
  result = ::renameatx_np(state.sourceParent.get(), state.source.filename().c_str(), state.destinationParent.get(),
                          state.destination.filename().c_str(), RENAME_EXCL);
#  else
  failure("Atomic no-replace moves are unavailable on this platform");
#  endif
  if (result != 0)
    failure("Cannot move book without replacing a destination: errno " + std::to_string(errno));
  state.performed = true;
  if (::fsync(state.file.get()) != 0 || ::fsync(state.sourceParent.get()) != 0 ||
      ::fsync(state.destinationParent.get()) != 0) {
    failure("Book moved but filesystem synchronization failed; restart Reader to recover");
  }
#endif
  state.checkParents();
  if (libraryFileIdentity(state.destination) != std::optional(state.token)) {
    failure("Moved file identity changed; pending operation needs recovery");
  }
}

bool LibraryFileMove::crossVolume() const noexcept {
  return impl_->differentVolume;
}

const std::string &LibraryFileMove::fileKey() const noexcept {
  return impl_->key;
}

std::unique_ptr<LibraryFileMove> LibraryFileMove::createTemporary(const std::filesystem::path &path) {
  auto result = std::unique_ptr<LibraryFileMove>(new LibraryFileMove());
  result->impl_ = std::make_unique<Impl>(path, path, false, true);
  return result;
}

namespace {
#ifdef _WIN32
constexpr std::size_t COPY_BUFFER_BYTES = 64 * 1024;

void checkCopyStop(std::stop_token stop) {
  if (stop.stop_requested())
    failure("Book move cancelled; its journal protects the remaining files");
}

void rewindFile(HANDLE file) {
  LARGE_INTEGER zero{};
  if (!SetFilePointerEx(file, zero, nullptr, FILE_BEGIN))
    failure("Cannot seek a book copy handle");
}

DWORD readChunk(HANDLE file, std::array<char, COPY_BUFFER_BYTES> &buffer) {
  DWORD count{};
  if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr))
    failure("Cannot read book copy bytes");
  return count;
}
#endif
} // namespace

bool LibraryFileMove::copyChunkTo(LibraryFileMove &temporary, std::stop_token stop) {
#ifdef _WIN32
  checkCopyStop(stop);
  std::array<char, COPY_BUFFER_BYTES> buffer{};
  const auto count = readChunk(impl_->file.get(), buffer);
  if (!count)
    return false;
  DWORD offset{};
  while (offset < count) {
    checkCopyStop(stop);
    DWORD written{};
    if (!WriteFile(temporary.impl_->file.get(), buffer.data() + offset, count - offset, &written, nullptr) ||
        !written) {
      failure("Cannot write temporary book copy");
    }
    offset += written;
  }
  return true;
#else
  (void)temporary;
  (void)stop;
  failure("Cross-volume book copies are not supported on this platform");
#endif
}

void LibraryFileMove::copyTo(LibraryFileMove &temporary, std::stop_token stop) {
#ifdef _WIN32
  auto &source = *impl_;
  auto &target = *temporary.impl_;
  source.checkParents();
  target.checkParents();
  if (nativeIdentity(source.file.get(), false) != source.token || nativeIdentity(target.file.get(), true) != target.key)
    failure("Copy handle identity changed");
  rewindFile(source.file.get());
  rewindFile(target.file.get());
  while (copyChunkTo(temporary, stop)) {
  }
  FILETIME modified{};
  if (!GetFileTime(source.file.get(), nullptr, nullptr, &modified) ||
      !SetFileTime(target.file.get(), nullptr, nullptr, &modified) || !FlushFileBuffers(target.file.get())) {
    failure("Cannot preserve and synchronize the copied book timestamp");
  }
  const auto writtenVersion = nativeIdentity(target.file.get(), false);
  // Closing the writing handle is part of timestamp validation: filesystems may
  // defer last-write updates until close. Reacquire by persistent identity before
  // trusting the exact version, and retain that new handle through publication.
  auto continuity = openHandle(target.source, false, false);
  if (nativeIdentity(continuity.get(), true) != target.key)
    failure("Copied file identity changed before writer close");
  target.file.checkedClose();
  auto sealed = openHandle(target.source, false, true);
  if (nativeIdentity(sealed.get(), true) != target.key || nativeIdentity(sealed.get(), false) != writtenVersion) {
    failure("Copied book version changed when its writing handle closed");
  }
  target.file = std::move(sealed);
  target.token = writtenVersion;
  if (nativeIdentity(source.file.get(), false) != source.token)
    failure("Source changed during copy");
  // The public position guard uses file_clock ticks. Refuse rounding rather than relaxing that guard.
  std::error_code error;
  const auto sourceTime = std::filesystem::last_write_time(source.source, error);
  if (error)
    failure("Cannot verify source timestamp after copying");
  const auto targetTime = std::filesystem::last_write_time(target.source, error);
  if (error || sourceTime != targetTime)
    failure("Destination filesystem cannot preserve the exact book timestamp");
#else
  (void)temporary;
  (void)stop;
  failure("Cross-volume book copies are not supported on this platform");
#endif
}

bool LibraryFileMove::sameBytes(LibraryFileMove &other, std::stop_token stop) {
#ifdef _WIN32
  auto &first = *impl_;
  auto &second = *other.impl_;
  if (nativeIdentity(first.file.get(), false) != first.token ||
      nativeIdentity(second.file.get(), false) != second.token)
    failure("Book version changed before comparison");
  rewindFile(first.file.get());
  rewindFile(second.file.get());
  std::array<char, COPY_BUFFER_BYTES> firstBytes{}, secondBytes{};
  while (true) {
    checkCopyStop(stop);
    const auto a = readChunk(first.file.get(), firstBytes);
    const auto b = readChunk(second.file.get(), secondBytes);
    if (a != b || !std::equal(firstBytes.begin(), firstBytes.begin() + a, secondBytes.begin()))
      return false;
    if (!a)
      break;
  }
  if (nativeIdentity(first.file.get(), false) != first.token ||
      nativeIdentity(second.file.get(), false) != second.token)
    failure("Book version changed during comparison");
  return true;
#else
  (void)other;
  (void)stop;
  failure("Cross-volume book comparison is not supported on this platform");
#endif
}

void LibraryFileMove::publishTo(const std::filesystem::path &destination) {
  auto &state = *impl_;
  const auto resolved = libraryMoveDestination(destination);
  if (resolved.parent_path() != state.source.parent_path())
    failure("Temporary publication must stay in its held directory");
  state.destination = resolved;
  perform();
  state.source = resolved;
}

void LibraryFileMove::requireUnnamedStream() const {
#ifdef _WIN32
  // The first cross-volume implementation copies the unnamed stream only.
  // A bounded native query fails closed rather than discarding annotations or other named data.
  constexpr std::size_t STREAM_QUERY_BYTES = 64 * 1024;
  alignas(FILE_STREAM_INFO) std::array<std::byte, STREAM_QUERY_BYTES> storage{};
  if (!GetFileInformationByHandleEx(impl_->file.get(), FileStreamInfo, storage.data(),
                                    static_cast<DWORD>(storage.size()))) {
    failure("Cannot verify the absence of additional book data streams");
  }
  std::size_t offset{};
  for (;;) {
    constexpr auto HEADER_BYTES = offsetof(FILE_STREAM_INFO, StreamName);
    if (offset > storage.size() - HEADER_BYTES)
      failure("Invalid native stream information");
    const auto *entry = reinterpret_cast<const FILE_STREAM_INFO *>(storage.data() + offset);
    if (entry->StreamNameLength % sizeof(wchar_t) != 0 ||
        entry->StreamNameLength > storage.size() - offset - HEADER_BYTES) {
      failure("Invalid native stream name");
    }
    const std::wstring_view name(entry->StreamName, entry->StreamNameLength / sizeof(wchar_t));
    if (name != L"::$DATA")
      failure("Cross-volume Move cannot preserve additional named data streams");
    if (!entry->NextEntryOffset)
      break;
    if (entry->NextEntryOffset < HEADER_BYTES || entry->NextEntryOffset > storage.size() - offset) {
      failure("Invalid native stream offset");
    }
    offset += entry->NextEntryOffset;
  }
#else
  failure("Cross-volume stream inspection is only supported on Windows");
#endif
}

void LibraryFileMove::eraseOwned(std::string_view expectedKey, bool requireVersion) {
#ifdef _WIN32
  auto &state = *impl_;
  if (state.key != expectedKey || libraryFileKey(state.source) != std::optional(std::string(expectedKey)) ||
      (requireVersion && nativeIdentity(state.file.get(), false) != state.token)) {
    failure("Refusing to remove a file whose identity or version changed");
  }
  if (requireVersion)
    requireUnnamedStream();
  FILE_DISPOSITION_INFO_EX disposition{};
  disposition.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS;
  if (!SetFileInformationByHandle(state.file.get(), FileDispositionInfoEx, &disposition, sizeof(disposition))) {
    const auto error = GetLastError();
    if (error != ERROR_INVALID_PARAMETER && error != ERROR_NOT_SUPPORTED)
      failure("Cannot retire the held original book");
    FILE_DISPOSITION_INFO ordinary{TRUE};
    if (!SetFileInformationByHandle(state.file.get(), FileDispositionInfo, &ordinary, sizeof(ordinary))) {
      failure("Cannot retire the held original book");
    }
  }
  // Closing is part of retirement: accepted delete-pending alone must not clear the journal.
  state.file.checkedClose();
  const auto remaining = libraryFileKey(state.source);
  if (remaining && *remaining == expectedKey)
    failure("Original book deletion is still pending; restart to finish cleanup");
#else
  (void)expectedKey;
  (void)requireVersion;
  failure("Identity-safe cross-volume cleanup is not supported on this platform");
#endif
}

} // namespace reader::detail
