// Copyright (c) 2026 ttldtor.
// Copyright (c) 2026 Lev Matyushkin.
// SPDX-License-Identifier: BSL-1.0 AND MIT

#include "codec.hpp"
#include "zp.hpp"

#include <array>
#include <limits>
#include <numeric>

namespace reader::djvu {
namespace {
constexpr std::size_t BZZ_CONTEXT_COUNT = 300;
constexpr std::size_t FREQUENCY_SLOTS = 4;
constexpr std::size_t LEVEL_CONTEXTS = 3;
constexpr std::size_t MAX_BZZ_BLOCK_BYTES = 4 * 1024 * 1024;
constexpr std::size_t ZP_TAIL_SLACK_BYTES = 16;
constexpr std::uint32_t FREQUENCY_RESCALE_LIMIT = 0x10000000;

using States = std::array<std::uint8_t, BZZ_CONTEXT_COUNT>;

void checkTail(const ZpDecoder &decoder) {
  if (decoder.syntheticBytes() > ZP_TAIL_SLACK_BYTES) {
    invalid("DjVu BZZ arithmetic stream is truncated");
  }
}

std::uint32_t rawBits(ZpDecoder &decoder, unsigned count) {
  std::uint32_t value{};

  for (unsigned bit = 0; bit < count; ++bit) {
    value = (value << 1) | static_cast<std::uint32_t>(decoder.decodePassthrough());
  }

  checkTail(decoder);

  return value;
}

std::uint32_t contextBits(ZpDecoder &decoder, States &states, std::size_t base, unsigned count) {
  const auto limit = 1u << count;
  std::uint32_t node = 1;

  while (node < limit) {
    const bool bit = decoder.decodeBit(states[base + node - 1]);

    node = (node << 1) | static_cast<std::uint32_t>(bit);
  }

  return node - limit;
}

std::size_t mtfPosition(ZpDecoder &decoder, States &states, std::size_t previous) {
  const auto initialContext = std::min(previous, LEVEL_CONTEXTS - 1);

  if (decoder.decodeBit(states[initialContext])) {
    return 0;
  }

  if (decoder.decodeBit(states[LEVEL_CONTEXTS + initialContext])) {
    return 1;
  }

  std::size_t offset = 2 * LEVEL_CONTEXTS;

  for (unsigned bits = 1; bits <= 7; ++bits) {
    const auto firstPosition = 1u << bits;

    if (decoder.decodeBit(states[offset])) {
      return firstPosition + contextBits(decoder, states, offset + 1, bits);
    }

    offset += firstPosition;
  }

  return 256;
}

Vector<std::uint8_t> decodeMtf(ZpDecoder &decoder, States &states, std::size_t count, std::size_t &marker,
                               Context &context) {
  unsigned frequencyShift{};

  if (decoder.decodePassthrough()) {
    frequencyShift = decoder.decodePassthrough() ? 2 : 1;
  }

  std::array<std::uint8_t, 256> order;

  context.step(order.size());
  std::iota(order.begin(), order.end(), std::uint8_t{});

  std::array<std::uint32_t, FREQUENCY_SLOTS> frequencies{};
  std::uint32_t frequencyAdd = 4;
  std::size_t previous = LEVEL_CONTEXTS;
  context.step(count);

  Vector<std::uint8_t> transformed(count, &context.memory);

  marker = count;

  for (std::size_t index = 0; index < count; ++index) {
    context.step();
    checkTail(decoder);
    previous = mtfPosition(decoder, states, previous);

    if (previous == order.size()) {
      if (marker != count) {
        invalid("DjVu BZZ block contains multiple end markers");
      }

      marker = index;

      continue;
    }

    const auto symbol = order[previous];

    transformed[index] = symbol;
    frequencyAdd += frequencyAdd >> frequencyShift;

    if (frequencyAdd > FREQUENCY_RESCALE_LIMIT) {
      frequencyAdd >>= 24;

      for (auto &frequency : frequencies) {
        frequency >>= 24;
      }
    }

    auto combined = frequencyAdd;

    if (previous < FREQUENCY_SLOTS) {
      combined += std::min(frequencies[previous], std::numeric_limits<std::uint32_t>::max() - combined);
    }

    auto insertAt = previous;

    if (insertAt >= FREQUENCY_SLOTS) {
      context.step(insertAt - (FREQUENCY_SLOTS - 1));
      std::move_backward(order.begin() + (FREQUENCY_SLOTS - 1), order.begin() + insertAt, order.begin() + insertAt + 1);
      insertAt = FREQUENCY_SLOTS - 1;
    }

    while (insertAt > 0 && combined >= frequencies[insertAt - 1]) {
      order[insertAt] = order[insertAt - 1];
      frequencies[insertAt] = frequencies[insertAt - 1];
      --insertAt;
    }

    order[insertAt] = symbol;
    frequencies[insertAt] = combined;
  }

  checkTail(decoder);

  if (marker == count) {
    invalid("DjVu BZZ block has no end marker");
  }

  return transformed;
}

void inverseBwt(Bytes transformed, std::size_t marker, std::span<std::uint8_t> output, Context &context) {
  std::array<std::uint32_t, 256> occurrences{};

  context.step(transformed.size());

  Vector<std::uint32_t> rank(transformed.size(), &context.memory);

  for (std::size_t index = 0; index < transformed.size(); ++index) {
    context.step();

    if (index != marker) {
      const auto symbol = transformed[index];

      rank[index] = (static_cast<std::uint32_t>(symbol) << 24) | occurrences[symbol]++;
    }
  }

  std::array<std::uint32_t, 256> sortedStart{};
  std::uint32_t total = 1;

  context.step(sortedStart.size());

  for (std::size_t symbol = 0; symbol < sortedStart.size(); ++symbol) {
    sortedStart[symbol] = total;
    total += occurrences[symbol];
  }

  std::size_t follow{};

  for (auto index = output.size(); index > 0; --index) {
    context.step();

    if (follow >= rank.size() || follow == marker) {
      invalid("DjVu BZZ block has an invalid inverse transform");
    }

    const auto packed = rank[follow];
    const auto symbol = static_cast<std::uint8_t>(packed >> 24);

    output[index - 1] = symbol;
    follow = sortedStart[symbol] + (packed & 0x00ffffffu);
  }

  if (follow != marker) {
    invalid("DjVu BZZ inverse transform does not reach its end marker");
  }
}
} // namespace

Vector<std::uint8_t> decodeBzz(Bytes input, Context &context, std::size_t maxOutput) {
  ZpDecoder decoder(input, context);
  States states{};
  Vector<std::uint8_t> output(&context.memory);

  for (;;) {
    const auto blockBytes = static_cast<std::size_t>(rawBits(decoder, 24));

    if (blockBytes == 0) {
      return output;
    }

    if (blockBytes > MAX_BZZ_BLOCK_BYTES || blockBytes - 1 > maxOutput - output.size()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DjVu BZZ output exceeds the configured byte limit");
    }

    std::size_t marker{};
    const auto transformed = decodeMtf(decoder, states, blockBytes, marker, context);
    const auto first = output.size();

    context.step(blockBytes - 1);
    output.resize(first + blockBytes - 1);
    inverseBwt(transformed, marker, std::span(output).subspan(first), context);
  }
}
} // namespace reader::djvu
