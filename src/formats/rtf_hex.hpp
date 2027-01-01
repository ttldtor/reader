// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <string_view>

namespace reader::formats {
// Decode exactly two ASCII hex digits or throw INVALID_DOCUMENT.
unsigned char decodeRtfHexByte(std::string_view digits);
} // namespace reader::formats
