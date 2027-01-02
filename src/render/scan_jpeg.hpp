// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>
#include <vector>

namespace reader {
// Synchronous PDF DCTDecode adapter. Borrow the bounded stream and return owning
// samples only if both JPEG header and decoder agree with the PDF dictionary.
// Four-channel streams retain CMYK samples for the PDF Decode mapping.
// Reports ReaderError on cancellation, invalid dimensions or data.
std::vector<std::uint8_t> decodeScanJpeg(std::span<const std::uint8_t> data, std::size_t width, std::size_t height,
                                         unsigned components, std::stop_token stop);
} // namespace reader
