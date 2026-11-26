// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>
#include <vector>

namespace reader::formats::chm {
/** @brief Validated CHM reset metadata; frame offsets are relative to the compressed span. */
struct LzxResetTable {
  std::span<const std::uint64_t> frameOffsets; ///< Borrowed only for decodeLzx; one offset per 32 KiB frame.
  std::uint64_t uncompressedBytes{};           ///< Exact section output length in bytes.
  std::uint32_t resetIntervalFrames{};         ///< Positive number of frames between coding-state resets.
  std::uint32_t windowBytes{};                 ///< Power of two from 32 KiB through 2 MiB.
};

/** @brief Explicit admission and decoding-work budgets; zero denies the corresponding resource. */
struct LzxLimits {
  std::uint64_t maxInputBytes{};  ///< Maximum compressed span length.
  std::uint64_t maxOutputBytes{}; ///< Maximum owning result length.
  std::uint64_t maxWindowBytes{}; ///< Maximum additional raw-history allocation.
  std::uint64_t maxWorkUnits{};   ///< Bound on bit reads, tree construction and output-byte work.
};

/**
 * @brief Decode a complete CHM MSCompressed section without publishing partial output.
 * @param compressed Borrowed frame bytes, without CAB or LZXD chunk-size prefixes.
 * @param reset Borrowed metadata; coding state resets, but raw window history survives each reset.
 * @param limits Explicit limits checked before allocation and during all variable decoding work.
 * @param stop Cancellation token borrowed for this synchronous call only.
 * @return Owning decoded section. Throws ReaderError for malformed data, exhausted limits or cancellation;
 * allocation failure remains std::bad_alloc. No state or borrowed input survives the call. Thread safe
 * for independent calls. E8 translation never modifies the retained raw match history.
 */
std::vector<std::byte> decodeLzx(std::span<const std::byte> compressed, const LzxResetTable &reset,
                                 const LzxLimits &limits, std::stop_token stop = {});
} // namespace reader::formats::chm