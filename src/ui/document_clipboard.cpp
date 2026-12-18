// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "document_clipboard.hpp"

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>

#  include <cstring>
#endif

namespace reader {
PathCopyResult copyDocumentPath(std::string_view utf8) noexcept {
#ifdef _WIN32
  constexpr std::size_t MAX_PATH_BYTES = 128 * 1024;

  if (utf8.empty() || utf8.size() > MAX_PATH_BYTES || utf8.find('\0') != std::string_view::npos) {
    return PathCopyResult::FAILED;
  }

  const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                        static_cast<int>(utf8.size()), nullptr, 0);

  if (!length) {
    return PathCopyResult::FAILED;
  }

  const auto bytes = (static_cast<std::size_t>(length) + 1) * sizeof(wchar_t);
  const auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes);

  if (!memory) {
    return PathCopyResult::FAILED;
  }

  auto *text = static_cast<wchar_t *>(GlobalLock(memory));

  if (!text) {
    GlobalFree(memory);

    return PathCopyResult::FAILED;
  }

  const auto converted = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), text, length);
  text[length] = L'\0';
  GlobalUnlock(memory);

  if (converted != length) {
    GlobalFree(memory);

    return PathCopyResult::FAILED;
  }

  // A non-null owner is required after EmptyClipboard; HWND_MESSAGE opens no UI.
  const auto owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                     GetModuleHandleW(nullptr), nullptr);

  if (!owner || !OpenClipboard(owner)) {
    if (owner) {
      DestroyWindow(owner);
    }

    GlobalFree(memory);

    return PathCopyResult::FAILED;
  }

  const bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
  CloseClipboard();
  DestroyWindow(owner);

  if (!copied) {
    GlobalFree(memory);
  }

  return copied ? PathCopyResult::COPIED : PathCopyResult::FAILED;
#else
  (void)utf8;

  return PathCopyResult::UNAVAILABLE;
#endif
}
} // namespace reader
