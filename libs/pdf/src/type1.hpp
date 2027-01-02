// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "content.hpp"

namespace reader_pdf::detail {
// Own the parsed Type 1 data. Neither the source views nor the preparation
// charge callback survive this call. Each glyph uses its caller's charge.
Font makeType1(std::vector<std::uint8_t> bytes, std::size_t clearLength, std::size_t encryptedLength,
               std::map<unsigned, std::string> names, bool pdfEncoding, bool winAnsi, const Charge &charge);
} // namespace reader_pdf::detail
