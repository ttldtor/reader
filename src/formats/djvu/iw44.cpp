// Copyright (c) 2026 ttldtor and Lev Matyushkin.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// Scalar C++ adaptation of the MIT-licensed djvu-iw44 production decoder.

#include "codec.hpp"
#include "zp.hpp"

#include <array>
#include <bit>
#include <optional>

namespace reader::djvu {
namespace {
constexpr std::size_t BLOCK_SIDE = 32;
constexpr std::size_t BLOCK_COEFFICIENTS = BLOCK_SIDE * BLOCK_SIDE;
constexpr std::uint8_t ZERO = 1;
constexpr std::uint8_t ACTIVE = 2;
constexpr std::uint8_t NEW = 4;
constexpr std::uint8_t UNKNOWN = 8;
constexpr std::array<std::array<std::size_t, 2>, 10> BAND_BUCKETS = {
  {{0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, 7}, {8, 11}, {12, 15}, {16, 31}, {32, 47}, {48, 63}}};
constexpr std::array<std::uint32_t, 16> QUANT_LOW = {0x4000,  0x8000,  0x8000,  0x10000, 0x10000, 0x10000,
                                                     0x10000, 0x10000, 0x10000, 0x10000, 0x10000, 0x10000,
                                                     0x20000, 0x20000, 0x20000, 0x20000};
constexpr std::array<std::uint32_t, 10> QUANT_HIGH = {0,       0x20000, 0x20000, 0x40000, 0x40000,
                                                      0x40000, 0x80000, 0x40000, 0x40000, 0x80000};

// Narrowing is modulo 2^16, including hostile coefficient values. Arithmetic
// uses i32 multiplication instead of shifting negative signed operands.
std::int16_t wrapCoefficient(std::int32_t value) {
  return std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(value));
}

std::size_t zigzagCoordinate(std::size_t index) {
  return ((index & 1) << 4) | ((index & 4) << 1) | ((index & 16) >> 2) | ((index & 64) >> 5) | ((index & 256) >> 8);
}

// The horizontal lifting boundary retains its last odd sample at positions
// 2 and 4; the vertical boundary zero-extends. Keep this distinction explicit.
void inverseLine(std::int16_t *line, std::size_t count, std::size_t pitch, bool horizontal, Context &context) {
  context.step(count * 2);

  const auto last = count - 1;
  auto sample = [&](std::size_t i) -> std::int32_t {
    return line[i * pitch];
  };
  auto store = [&](std::size_t i, std::int32_t value) {
    line[i * pitch] = wrapCoefficient(value);
  };
  std::int32_t previous1 = 0;
  std::int32_t next1 = 0;
  std::int32_t next3 = last >= 1 ? sample(1) : 0;

  for (std::size_t k = 0; k <= last; k += 2) {
    const auto previous3 = previous1;

    previous1 = next1;
    next1 = next3;
    next3 = k + 3 <= last ? sample(k + 3) : horizontal && (k == 2 || k == 4) ? next1 : 0;
    store(k, sample(k) - ((9 * (previous1 + next1) - previous3 - next3 + 16) >> 5));
  }

  if (last == 0) {
    return;
  }

  previous1 = sample(0);
  next1 = last >= 2 ? sample(2) : 0;
  store(1, sample(1) + (last >= 2 ? (previous1 + next1 + 1) >> 1 : previous1));
  next3 = last >= 4 ? sample(4) : 0;

  std::size_t k = 3;

  for (; k + 3 <= last; k += 2) {
    const auto previous3 = previous1;

    previous1 = next1;
    next1 = next3;
    next3 = sample(k + 3);
    store(k, sample(k) + ((9 * (previous1 + next1) - previous3 - next3 + 8) >> 4));
  }

  for (; k <= last; k += 2) {
    previous1 = next1;
    next1 = next3;
    next3 = 0;
    store(k, sample(k) + (k < last ? (previous1 + next1 + 1) >> 1 : previous1));
  }
}

struct ReconstructedPlane {
  Vector<std::int16_t> samples;
  std::size_t stride;

  explicit ReconstructedPlane(MemoryBudget *memory, std::size_t rowStride) : samples(memory), stride(rowStride) {
  }
};

class Plane {
public:
  Plane(std::size_t width, std::size_t height, Context &context)
      : width_(width), height_(height), blockColumns_((width + 31) / 32), coefficients_(&context.memory) {
    const auto coefficientCount = blockColumns_ * ((height + 31) / 32) * BLOCK_COEFFICIENTS;

    context.step(coefficientCount);
    coefficients_.resize(coefficientCount);
  }

  void decodeSlice(ZpDecoder &zp, Context &context) {
    context.step();

    if (!isNullSlice()) {
      const auto [first, last] = BAND_BUCKETS[band_];

      for (std::size_t block = 0; block < coefficients_.size(); block += BLOCK_COEFFICIENTS) {
        context.step((last - first + 1) * 16);
        computeFlags(block);

        if (decodeBand(zp) && decodeBuckets(zp, block)) {
          decodeNew(zp, block);
        }

        if ((blockState_ & ACTIVE) != 0) {
          decodeActive(zp, block);
        }
      }
    }

    quantHigh_[band_] >>= 1;

    if (band_ == 0) {
      for (auto &step : quantLow_) {
        step >>= 1;
      }
    }

    band_ = (band_ + 1) % BAND_BUCKETS.size();
  }

  ReconstructedPlane reconstruct(std::size_t subsample, Context &context) const {
    const auto blockSide = BLOCK_SIDE / subsample;
    const auto stride = blockColumns_ * blockSide;
    const auto rows = ((height_ + 31) / 32) * blockSide;
    const auto width = (width_ + subsample - 1) / subsample;
    const auto height = (height_ + subsample - 1) / subsample;
    ReconstructedPlane plane(&context.memory, stride);

    context.step(stride * rows);
    plane.samples.resize(stride * rows);

    for (std::size_t block = 0; block < coefficients_.size() / BLOCK_COEFFICIENTS; ++block) {
      context.step(blockSide * blockSide);

      for (std::size_t i = 0; i < blockSide * blockSide; ++i) {
        const auto row = block / blockColumns_ * blockSide + zigzagCoordinate(i >> 1) / subsample;
        const auto column = block % blockColumns_ * blockSide + zigzagCoordinate(i) / subsample;

        plane.samples[row * stride + column] = coefficients_[block * BLOCK_COEFFICIENTS + i];
      }
    }

    // Compact scatter omits finer wavelet levels, so reconstruction allocates
    // only the requested output grid rather than full-resolution samples.
    for (std::size_t scale = 16 / subsample; scale != 0; scale /= 2) {
      for (std::size_t column = 0; column < width; column += scale) {
        inverseLine(plane.samples.data() + column, (height + scale - 1) / scale, stride * scale, false, context);
      }

      for (std::size_t row = 0; row < height; row += scale) {
        inverseLine(plane.samples.data() + row * stride, (width + scale - 1) / scale, scale, true, context);
      }
    }

    return plane;
  }

private:
  bool isNullSlice() {
    if (band_ != 0) {
      const auto threshold = quantHigh_[band_];

      return threshold == 0 || threshold >= 0x8000;
    }

    bool null = true;

    for (std::size_t i = 0; i < 16; ++i) {
      const auto threshold = quantLow_[i];

      coefficientState_[0][i] = threshold != 0 && threshold < 0x8000 ? UNKNOWN : ZERO;
      null = null && coefficientState_[0][i] == ZERO;
    }

    return null;
  }

  void computeFlags(std::size_t block) {
    const auto [first, last] = BAND_BUCKETS[band_];

    blockState_ = 0;

    for (auto bucket = first; bucket <= last; ++bucket) {
      auto &flags = coefficientState_[bucket - first];
      auto &state = bucketState_[bucket - first];

      state = 0;

      for (std::size_t i = 0; i < 16; ++i) {
        if (band_ != 0 || flags[i] != ZERO) {
          flags[i] = coefficients_[block + bucket * 16 + i] == 0 ? UNKNOWN : ACTIVE;
        }

        state |= flags[i];
      }

      blockState_ |= state;
    }
  }

  bool decodeBand(ZpDecoder &zp) {
    const auto [first, last] = BAND_BUCKETS[band_];

    if (last - first + 1 < 16 || (blockState_ & ACTIVE) != 0 ||
        ((blockState_ & UNKNOWN) != 0 && zp.decodeBit(bucketContext_))) {
      blockState_ |= NEW;
    }

    return (blockState_ & NEW) != 0;
  }

  bool decodeBuckets(ZpDecoder &zp, std::size_t block) {
    const auto [first, last] = BAND_BUCKETS[band_];
    bool anyNew = false;

    for (auto bucket = first; bucket <= last; ++bucket) {
      auto &state = bucketState_[bucket - first];

      if ((state & UNKNOWN) == 0) {
        continue;
      }

      std::size_t count = 0;

      if (band_ != 0) {
        for (std::size_t i = 4 * bucket; i < 4 * bucket + 4; ++i) {
          count += coefficients_[block + i] != 0;
        }

        count = std::min(count, std::size_t{3});
      }

      if ((blockState_ & ACTIVE) != 0) {
        count |= 4;
      }

      if (zp.decodeBit(coefficientContext_[count + band_ * 8])) {
        state |= NEW;
        anyNew = true;
      }
    }

    return anyNew;
  }

  void decodeNew(ZpDecoder &zp, std::size_t block) {
    const auto [first, last] = BAND_BUCKETS[band_];

    for (auto bucket = first; bucket <= last; ++bucket) {
      const auto state = bucketState_[bucket - first];

      if ((state & NEW) == 0) {
        continue;
      }

      const auto &flags = coefficientState_[bucket - first];
      const std::size_t shift = (state & ACTIVE) != 0 ? 8 : 0;
      auto remaining = static_cast<std::size_t>(std::count_if(flags.begin(), flags.end(), [](auto flag) {
        return (flag & UNKNOWN) != 0;
      }));

      for (std::size_t i = 0; i < 16; ++i) {
        if ((flags[i] & UNKNOWN) == 0) {
          continue;
        }

        if (zp.decodeBit(activationContext_[shift + std::min(remaining, std::size_t{7})])) {
          const auto sign = zp.decodePassthroughIw44() ? -1 : 1;
          const auto step = static_cast<std::int32_t>(band_ == 0 ? quantLow_[i] : quantHigh_[band_]);

          coefficients_[block + bucket * 16 + i] = wrapCoefficient(sign * (step + (step >> 1) - (step >> 3)));
          remaining = 0;
        }

        if (remaining != 0) {
          --remaining;
        }
      }
    }
  }

  void decodeActive(ZpDecoder &zp, std::size_t block) {
    const auto [first, last] = BAND_BUCKETS[band_];

    for (auto bucket = first; bucket <= last; ++bucket) {
      const auto &flags = coefficientState_[bucket - first];

      for (std::size_t i = 0; i < 16; ++i) {
        if ((flags[i] & ACTIVE) == 0) {
          continue;
        }

        auto &coefficient = coefficients_[block + bucket * 16 + i];
        auto magnitude = coefficient < 0 ? -static_cast<std::int32_t>(coefficient) : coefficient;
        const auto step = static_cast<std::int32_t>(band_ == 0 ? quantLow_[i] : quantHigh_[band_]);
        bool increase;

        if (magnitude <= 3 * step) {
          increase = zp.decodeBit(increaseContext_);
          magnitude += step >> 2;
        } else {
          increase = zp.decodePassthroughIw44();
        }

        magnitude += increase ? step >> 1 : -step + (step >> 1);
        coefficient = wrapCoefficient(coefficient < 0 ? -magnitude : magnitude);
      }
    }
  }

  std::size_t width_;
  std::size_t height_;
  std::size_t blockColumns_;
  Vector<std::int16_t> coefficients_;
  std::array<std::uint32_t, 16> quantLow_ = QUANT_LOW;
  std::array<std::uint32_t, 10> quantHigh_ = QUANT_HIGH;
  std::size_t band_{};
  std::uint8_t bucketContext_{};
  std::array<std::uint8_t, 80> coefficientContext_{};
  std::array<std::uint8_t, 16> activationContext_{};
  std::uint8_t increaseContext_{};
  std::array<std::array<std::uint8_t, 16>, 16> coefficientState_{};
  std::array<std::uint8_t, 16> bucketState_{};
  std::uint8_t blockState_{};
};

int normalize(std::int16_t sample) {
  return std::clamp((static_cast<int>(sample) + 32) >> 6, -128, 127);
}

std::uint8_t clampColor(int sample) {
  return static_cast<std::uint8_t>(std::clamp(sample, 0, 255));
}
} // namespace

Raster decodeIw44(std::span<const Bytes> chunks, Context &context, unsigned subsample) {
  context.step();

  if (subsample == 0 || subsample > 16 || !std::has_single_bit(subsample)) {
    invalid("IW44 reconstruction subsample must be a power of two from 1 to 16");
  }

  if (chunks.empty()) {
    invalid("IW44 image has no chunks");
  }

  std::optional<Plane> luma;
  std::optional<Plane> blue;
  std::optional<Plane> red;
  std::size_t width = 0;
  std::size_t height = 0;
  std::size_t slice = 0;
  unsigned delay = 0;
  bool color = false;
  bool halfChroma = false;
  unsigned nextSerial = 0;

  for (auto chunk : chunks) {
    context.step();

    if (chunk.size() < 2 || chunk[0] != nextSerial) {
      invalid("IW44 chunk serial is missing or out of sequence");
    }

    std::size_t payload = 2;

    if (nextSerial == 0) {
      if (chunk.size() < 4) {
        invalid("IW44 image header is truncated");
      }

      const auto major = chunk[2] & 0x7f;
      const auto minor = chunk[3];

      if (major != 1 || minor > 2) {
        invalid("Unsupported IW44 stream version");
      }

      payload = minor >= 2 ? 9 : 8;

      if (chunk.size() < payload) {
        invalid("IW44 image header is truncated");
      }

      width = (static_cast<unsigned>(chunk[4]) << 8) | chunk[5];
      height = (static_cast<unsigned>(chunk[6]) << 8) | chunk[7];
      context.checkPixels(width, height);
      color = (chunk[2] & 0x80) == 0;
      delay = minor >= 2 ? chunk[8] & 0x7f : 0;
      halfChroma = color && minor >= 2 && (chunk[8] & 0x80) == 0;
      luma.emplace(width, height, context);

      if (color) {
        blue.emplace(width, height, context);
        red.emplace(width, height, context);
      }
    }

    // Arithmetic streams may end with zero or one explicit byte: the coder's
    // specified synthetic 0xff tail also supplies its initial two bytes.
    const auto raw = chunk.subspan(payload);
    const std::array<std::uint8_t, 2> padded = {raw.empty() ? std::uint8_t{0xff} : raw.front(), 0xff};
    ZpDecoder zp(raw.size() < 2 ? Bytes(padded) : raw, context);

    for (unsigned i = 0; i < chunk[1]; ++i) {
      ++slice;
      luma->decodeSlice(zp, context);

      if (color && slice > delay) {
        blue->decodeSlice(zp, context);
        red->decodeSlice(zp, context);
      }
    }

    ++nextSerial;
  }

  auto y = luma->reconstruct(subsample, context);
  std::optional<ReconstructedPlane> cb;
  std::optional<ReconstructedPlane> cr;
  const auto chromaSubsample = std::max(halfChroma ? 2u : 1u, subsample);
  const auto chromaRatio = chromaSubsample / subsample;

  if (color) {
    cb.emplace(blue->reconstruct(chromaSubsample, context));
    cr.emplace(red->reconstruct(chromaSubsample, context));
  }

  width = (width + subsample - 1) / subsample;
  height = (height + subsample - 1) / subsample;

  Raster output(&context.memory);

  output.width = static_cast<std::uint32_t>(width);
  output.height = static_cast<std::uint32_t>(height);
  output.rgb.resize(width * height * 3);

  for (std::size_t row = 0; row < height; ++row) {
    context.step(width);

    for (std::size_t column = 0; column < width; ++column) {
      const auto value = normalize(y.samples[row * y.stride + column]);
      const auto target = ((height - 1 - row) * width + column) * 3;

      if (!color) {
        const auto gray = static_cast<std::uint8_t>(127 - value);

        output.rgb[target] = gray;
        output.rgb[target + 1] = gray;
        output.rgb[target + 2] = gray;

        continue;
      }

      const auto chromaIndex = row / chromaRatio * cb->stride + column / chromaRatio;
      const auto blueValue = normalize(cb->samples[chromaIndex]);
      const auto redValue = normalize(cr->samples[chromaIndex]);
      const auto redOffset = redValue + (redValue >> 1);
      const auto base = value + 128 - (blueValue >> 2);

      output.rgb[target] = clampColor(value + 128 + redOffset);
      output.rgb[target + 1] = clampColor(base - (redOffset >> 1));
      output.rgb[target + 2] = clampColor(base + 2 * blueValue);
    }
  }

  return output;
}
} // namespace reader::djvu
