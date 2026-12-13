// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "state_file.hpp"
#include "reader/document.hpp"
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <vector>
#ifdef _WIN32
#  define NOMINMAX
#  include <windows.h>
#else
#  include <unistd.h>
#endif

namespace reader::detail {
namespace {
constexpr unsigned TEMP_ATTEMPTS = 128;

[[noreturn]] void ioError(const char *message) {
  throw ReaderError(ErrorCode::IO_ERROR, message);
}
} // namespace

void atomicWrite(const std::filesystem::path &target, const std::string &data, StateWriteMessages messages) {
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
      ioError(messages.create);
    }
  }

  if (handle == INVALID_HANDLE_VALUE) {
    ioError(messages.allocate);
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
    ioError(messages.replace);
  }
#else
  auto pattern = target.string() + ".tmp-XXXXXX";
  std::vector<char> name(pattern.begin(), pattern.end());

  name.push_back('\0');

  const int descriptor = mkstemp(name.data());

  if (descriptor < 0) {
    ioError(messages.create);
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
    ioError(messages.replace);
  }
#endif
}

} // namespace reader::detail
