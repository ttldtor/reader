// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

// Installed-consumer check: configure this directory with CMAKE_PREFIX_PATH.
// Input is deliberately malformed in-memory data; no file or terminal I/O occurs.
#include <array>
#include <iostream>
#include <mobi/book.hpp>
#include <type_traits>

static_assert(std::is_copy_constructible_v<mobi::Book>);
static_assert(std::is_move_constructible_v<mobi::Book>);

int main() {
  const std::array<std::uint8_t, 3> malformed{1, 2, 3};

  try {
    (void)mobi::parse(malformed);
  } catch (const mobi::Error &error) {
    if (error.code() != mobi::ErrorCode::INVALID_DATA) {
      return 1;
    }

    std::cout << "Installed core resolved and returned an owning typed error\n";

    return 0;
  }

  return 1;
}
