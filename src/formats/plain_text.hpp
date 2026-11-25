// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "reader/document.hpp"
#include <cstdint>
#include <span>
#include <string>

namespace reader::formats {
std::string decodeText(std::span<const std::uint8_t> bytes, TextEncoding encoding, const Limits &limits);
Document loadText(std::span<const std::uint8_t> bytes, const LoadOptions &options, const Limits &limits);
} // namespace reader::formats
