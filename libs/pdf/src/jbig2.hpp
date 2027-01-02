// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "syntax.hpp"

namespace reader_pdf::detail {
/** Decode an embedded sequential JBIG2 image with optional global segments.
 * @param bytes Borrowed page segment data, valid for this synchronous call.
 * @param globals Borrowed global segment data, never retained.
 * @param width Expected unsigned image width in pixels.
 * @param height Expected unsigned image height in pixels.
 * @param budget Per-render cancellation and work/storage admission.
 * @return Owning grayscale samples, zero for black and 255 for white.
 * @throws Error on invalid dimensions, unsupported segments, limits or cancellation.
 */
std::vector<std::uint8_t> decodeJbig2(std::span<const std::uint8_t> bytes, std::span<const std::uint8_t> globals,
                                      std::size_t width, std::size_t height, Budget &budget);
} // namespace reader_pdf::detail
