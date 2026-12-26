// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "library_file_operation.hpp"
#include "reader/document.hpp"
#include <algorithm>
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
  std::string sourceParentIdentity, destinationParentIdentity, token;
  bool performed{};

  Impl(std::filesystem::path oldPath, std::filesystem::path newPath)
      : source(std::move(oldPath)), destination(std::move(newPath)) {
    if (!source.is_absolute() || source.lexically_normal() != source)
      failure("Invalid source file path");
#ifdef _WIN32
    validateWindowsLeaf(source);
#endif
    inspectComponents(source);
    destination = libraryMoveDestination(destination);
#ifdef _WIN32
    holdAncestors(source.parent_path());
    if (destination.parent_path() != source.parent_path()) {
      holdAncestors(destination.parent_path());
    }
#endif
    sourceParent = openHandle(source.parent_path(), true, true);
    destinationParent = openHandle(destination.parent_path(), true, true);
    file = openHandle(source, false, true);
    sourceParentIdentity = nativeIdentity(sourceParent.get(), true);
    destinationParentIdentity = nativeIdentity(destinationParent.get(), true);
    token = nativeIdentity(file.get(), false);
    if (nativeIdentity(file.get(), false, true) != nativeIdentity(destinationParent.get(), true, true)) {
      failure("Only moves within one filesystem volume are supported");
    }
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

LibraryFileMove::LibraryFileMove(std::filesystem::path source, std::filesystem::path destination)
    : impl_(std::make_unique<Impl>(std::move(source), std::move(destination))) {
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
} // namespace reader::detail
