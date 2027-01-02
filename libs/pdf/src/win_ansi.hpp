// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include <array>
#include <cstdint>

namespace reader_pdf::detail {
// WinAnsi uses bullets for the otherwise unused high slots. Its low
// control slots remain undefined. This differs from Windows CP1252.
inline std::uint32_t winAnsiScalar(unsigned code) {
  constexpr std::array<std::uint16_t, 32> HIGH = {0x20ac, 0x2022, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
                                                  0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x2022, 0x017d, 0x2022,
                                                  0x2022, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
                                                  0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x2022, 0x017e, 0x0178};
  if (code < 32 || code > 255) {
    return 0;
  }
  if (code == 127) {
    return 0x2022;
  }
  return code >= 128 && code < 160 ? HIGH[code - 128] : code;
}
} // namespace reader_pdf::detail
