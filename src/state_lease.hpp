// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "reader/document.hpp"
#include <filesystem>
#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/file.h>
#  include <unistd.h>
#endif

namespace reader::detail {
/** @brief Noncopyable owner of a nonblocking exclusive state-file OS lease.
 * Persistent sidecars ensure competing processes always lease the same file; they are never unlinked.
 * Only this instance's acquired handle/descriptor is closed on destruction; no process is stopped.
 */
class StateFileLease {
public:
  /** @brief Acquire the persistent sidecar immediately, without waiting for another writer.
   * @param path Target state file; .lock is appended to form the sidecar. The parent directory must exist.
   * @throws ReaderError With IO_ERROR if the sidecar cannot be opened or is already exclusively leased.
   */
  explicit StateFileLease(std::filesystem::path path) {
    path += ".lock";
#ifdef _WIN32
    handle_ =
      CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot acquire managed position lease (busy or unavailable)");
    }
#else
    descriptor_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (descriptor_ < 0) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot open managed position lease");
    }
    if (::flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
      ::close(descriptor_);
      descriptor_ = -1;
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot acquire managed position lease (busy or unavailable)");
    }
#endif
  }

  /** @brief Release only this owned OS lease, leaving its persistent sidecar in place. */
  ~StateFileLease() noexcept {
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

  /** @brief Prohibit duplicating ownership of one acquired OS handle. */
  StateFileLease(const StateFileLease &) = delete;
  /** @brief Prohibit replacing an owned lease through copying. */
  StateFileLease &operator=(const StateFileLease &) = delete;

private:
#ifdef _WIN32
  HANDLE handle_{INVALID_HANDLE_VALUE};
#else
  int descriptor_{-1};
#endif
};

} // namespace reader::detail
