// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>
#include <vector>

namespace reader {
/** @brief Decode one JPEG 2000 image with a PDF-supplied color space.
 * @param data Borrowed JPEG 2000 stream or JP2 container, valid only during this call.
 * @param width Expected unsigned sample columns.
 * @param height Expected unsigned sample rows.
 * @param components Expected number of 8-bit planes, one, three or four.
 * @param stop Cooperative cancellation observed on stream reads and during conversion.
 * @return Interleaved raw samples, including indices when the PDF declares an indexed color space.
 * @throws ReaderError for invalid data, unsupported profiles, budget exhaustion or cancellation.
 */
std::vector<std::uint8_t> decodeScanJpx(std::span<const std::uint8_t> data, std::size_t width, std::size_t height,
                                        unsigned components, std::stop_token stop);
} // namespace reader
