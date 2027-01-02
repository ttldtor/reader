// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "syntax.hpp"

namespace reader_pdf::detail {
namespace {
// Image predictors apply to encoded sample rows, before sample scaling or
// color conversion. Row padding is never a pixel, including for stencils.
std::vector<std::uint8_t> imageSamples(const Resources &r, const Object &image, const Scan &scan, unsigned bits,
                                       unsigned predictor) {
  const auto count = byteCount(scan.width, scan.height, scan.components, r.budget.limits.maxDecodedBytes);
  const auto rowSamples = scan.width * scan.components;
  const auto rowBytes = (rowSamples * bits + 7) / 8;
  const auto stride = rowBytes + (predictor >= 10 ? 1 : 0);
  const auto encodedCount = byteCount(stride, scan.height, 1, r.budget.limits.maxDecodedBytes);
  const auto input = r.bytes.subspan(image.streamOffset, image.streamLength);
  std::vector<std::uint8_t> packed;

  r.budget.charge(input.size());
  r.budget.allocate(encodedCount);

  if (scan.encoding) {
    if (*scan.encoding != ImageEncoding::FLATE || !r.inflate) {
      fail(ErrorCode::UNSUPPORTED, "Packed PDF image requires explicit Flate expansion");
    }

    packed = r.inflate(input, encodedCount, r.budget.stop);
    cancelled(r.budget.stop);
  } else {
    if (input.size() != encodedCount) {
      fail(ErrorCode::INVALID, "PDF image has an inconsistent packed sample count");
    }

    packed.assign(input.begin(), input.end());
  }

  if (packed.size() > encodedCount) {
    fail(ErrorCode::LIMIT, "Decoded PDF image exceeds its packed sample limit");
  }

  if (packed.size() != encodedCount) {
    fail(ErrorCode::INVALID, "PDF image has an inconsistent packed sample count");
  }

  if (predictor >= 10) {
    const auto pixelBytes = std::max<std::size_t>(1, (scan.components * bits + 7) / 8);
    std::size_t output{};

    for (std::size_t y = 0; y < scan.height; ++y) {
      r.budget.charge(rowBytes);

      const auto inputOffset = y * stride;
      const auto tag = packed[inputOffset];

      if (tag > 4 || (predictor != 15 && tag != predictor - 10)) {
        fail(ErrorCode::INVALID, "Invalid PDF image predictor row");
      }

      for (std::size_t x = 0; x < rowBytes; ++x) {
        const int left = x >= pixelBytes ? packed[output - pixelBytes] : 0;
        const int up = y ? packed[output - rowBytes] : 0;
        const int diagonal = y && x >= pixelBytes ? packed[output - rowBytes - pixelBytes] : 0;
        int delta{};

        switch (tag) {
        case 0:
          break;
        case 1:
          delta = left;
          break;
        case 2:
          delta = up;
          break;
        case 3:
          delta = (left + up) / 2;
          break;
        case 4: {
          const auto prediction = left + up - diagonal;
          const auto a = std::abs(prediction - left), b = std::abs(prediction - up),
                     c = std::abs(prediction - diagonal);
          delta = a <= b && a <= c ? left : b <= c ? up : diagonal;
          break;
        }
        }

        packed[output++] = static_cast<std::uint8_t>(packed[inputOffset + 1 + x] + delta);
      }
    }

    packed.resize(rowBytes * scan.height);
  }

  r.budget.allocate(count);
  std::vector<std::uint8_t> result(count);
  const auto maximum = (1u << bits) - 1;
  std::array<unsigned, 4> previous{};

  for (std::size_t y = 0; y < scan.height; ++y) {
    r.budget.charge(rowSamples);
    previous.fill(0);

    for (std::size_t x = 0; x < rowSamples; ++x) {
      const auto bit = x * bits;
      const auto byte = y * rowBytes + bit / 8;
      unsigned value{};

      if (bits == 16) {
        value = (unsigned(packed[byte]) << 8) | packed[byte + 1];
      } else {
        value = (packed[byte] >> (8 - bits - bit % 8)) & maximum;
      }

      if (predictor == 2) {
        auto &left = previous[x % scan.components];
        value = (value + left) & maximum;
        left = value;
      }

      result[y * rowSamples + x] = static_cast<std::uint8_t>((value * 255 + maximum / 2) / maximum);
    }
  }

  return result;
}
} // namespace
} // namespace reader_pdf::detail
