// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "zp.hpp"

#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
using namespace reader;
using namespace reader::djvu;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <class Function> void rejects(Function function, ErrorCode expected, const char *message) {
  try {
    function();
  } catch (const ReaderError &error) {
    check(error.code == expected, message);

    return;
  }

  throw std::runtime_error(message);
}

void rawBitTrace() {
  // At interval zero both passthrough modes keep interval zero. They return
  // the complement of each compressed code bit, in MSB-first order.
  constexpr std::array<std::uint8_t, 8> CODE{0xa5, 0x36, 0xf0, 0x0f, 0x81, 0x42, 0x00, 0xff};

  for (const bool iw44 : {false, true}) {
    Context context({}, 0, 1000, 1);
    ZpDecoder decoder(CODE, context);

    for (unsigned index = 0; index < 48; ++index) {
      const auto codeBit = (CODE[index / 8] >> (7 - index % 8)) & 1u;
      const bool actual = iw44 ? decoder.decodePassthroughIw44() : decoder.decodePassthrough();

      check(actual == (codeBit == 0), "ZP passthrough deviated from the hand-derived bit trace");
    }

    check(context.memory.used() == 0, "ZP unexpectedly allocated decoder memory");
  }
}

void adaptiveDecisionTrace() {
  constexpr std::array<std::uint8_t, 8> LOW_CODE{};
  constexpr std::array<std::uint8_t, 8> HIGH_CODE{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  Context context({}, 0, 1000, 1);
  ZpDecoder low(LOW_CODE, context);
  std::uint8_t zeroState{};

  // For state 0, probability is 0x8000 and initial interval is zero. The
  // low code selects LPS=1 and transition 145; high code selects MPS=0/84.
  check(low.decodeBit(zeroState) && zeroState == 145, "ZP initial LPS transition is incorrect");

  ZpDecoder high(HIGH_CODE, context);

  zeroState = 0;
  check(!high.decodeBit(zeroState) && zeroState == 84, "ZP initial MPS transition is incorrect");

  ZpDecoder inverted(LOW_CODE, context);
  std::uint8_t oneState = 1;

  check(!inverted.decodeBit(oneState) && oneState == 4, "ZP LPS did not invert the MPS bit");

  // Every externally supplied context byte is safe to index, including the
  // format table's padding states. Repeated transitions must retain that bound.
  for (unsigned initial = 0; initial < 256; ++initial) {
    Context budget({}, 0, 1000, 1);
    ZpDecoder decoder(HIGH_CODE, budget);
    auto state = static_cast<std::uint8_t>(initial);

    for (unsigned bit = 0; bit < 100; ++bit) {
      decoder.decodeBit(state);
    }
  }
}

void exhaustionAndLimits() {
  Context context({}, 0, 1000, 1);
  constexpr std::array<std::uint8_t, 1> SHORT{0xff};

  rejects(
    [&] {
      ZpDecoder decoder({}, context);
    },
    ErrorCode::INVALID_DOCUMENT, "ZP accepted an empty stream");
  rejects(
    [&] {
      ZpDecoder decoder(SHORT, context);
    },
    ErrorCode::INVALID_DOCUMENT, "ZP accepted a one-byte stream");

  constexpr std::array<std::uint8_t, 8> BYTES{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  ZpDecoder decoder(BYTES, context);

  check(!decoder.isExhausted() && decoder.syntheticBytes() == 0, "ZP marked real lookahead as synthetic input");

  while (!decoder.isExhausted()) {
    decoder.decodePassthrough();
  }

  check(decoder.syntheticBytes() == 0, "ZP lost the exact real-input exhaustion boundary");

  for (unsigned bit = 0; bit < 64; ++bit) {
    decoder.decodePassthrough();
  }

  check(decoder.syntheticBytes() > 0, "ZP did not account synthetic arithmetic tail bytes");

  Context bounded({}, 0, 3, 1);
  ZpDecoder limited(BYTES, bounded);

  limited.decodePassthrough();
  limited.decodePassthroughIw44();
  rejects(
    [&] {
      limited.decodePassthrough();
    },
    ErrorCode::LIMIT_EXCEEDED, "ZP ignored its work budget");

  std::stop_source stop;
  Context cancellable(stop.get_token(), 0, 100, 1);
  ZpDecoder cancelled(BYTES, cancellable);

  stop.request_stop();
  rejects(
    [&] {
      cancelled.decodePassthrough();
    },
    ErrorCode::IO_ERROR, "ZP ignored cancellation");
}

void bzzOriginalByte() {
  // Original one-byte block. The context-free header is the complemented
  // 24-bit size 2; frequency shift is zero and the first MTF index is 65.
  // The arithmetic tail selects the end marker and the size-zero terminator.
  constexpr std::array<std::uint8_t, 16> LETTER_A{0xff, 0xff, 0xfd, 0xff, 0x7d, 0xa8, 0xb0, 0xff,
                                                  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  Context context({}, 4096, 10000, 1);

  {
    const auto output = decodeBzz(LETTER_A, context, 1);

    check(output.size() == 1 && output[0] == 'A', "BZZ did not reconstruct the original one-byte block");
    check(context.memory.used() >= output.capacity(), "BZZ result storage is not charged to its memory resource");
  }

  check(context.memory.used() == 0, "BZZ result did not release its tracked allocation");

  Context truncated({}, 4096, 10000, 1);

  rejects(
    [&] {
      decodeBzz(std::span(LETTER_A).first(3), truncated, 1);
    },
    ErrorCode::INVALID_DOCUMENT, "BZZ accepted a missing MTF/arithmetic payload");
  check(truncated.memory.used() == 0, "BZZ leaked a partial block on invalid input");
}

void boundedArbitraryBlocks() {
  std::uint32_t random = 0x43a9f17u;

  for (std::uint32_t test = 0; test < 512; ++test) {
    std::array<std::uint8_t, 64> payload;

    for (auto &byte : payload) {
      random ^= random << 13;
      random ^= random >> 17;
      random ^= random << 5;
      byte = static_cast<std::uint8_t>(random);
    }

    const auto blockBytes = 1u + test % 64u;
    const auto complementedSize = 0xffffffu ^ blockBytes;

    payload[0] = static_cast<std::uint8_t>(complementedSize >> 16);
    payload[1] = static_cast<std::uint8_t>(complementedSize >> 8);
    payload[2] = static_cast<std::uint8_t>(complementedSize);

    Context context({}, 65536, 50000, 1);

    try {
      const auto output = decodeBzz(payload, context, 64);

      check(output.size() <= 64, "BZZ arbitrary payload bypassed the output limit");
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::INVALID_DOCUMENT || error.code == ErrorCode::LIMIT_EXCEEDED,
            "BZZ arbitrary payload produced an unexpected failure type");
    }

    check(context.memory.used() == 0, "BZZ arbitrary payload retained partial allocations");
  }
}

void bzzTerminationAndAdmission() {
  // A context-free ZP interval stays at zero, so these first three code bytes
  // represent the complemented 24-bit BZZ block size. All-ones means size zero.
  constexpr std::array<std::uint8_t, 8> EMPTY{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  Context emptyContext({}, 1024, 100, 1);

  {
    const auto empty = decodeBzz(EMPTY, emptyContext, 0);

    // Debug standard libraries may allocate iterator-control bookkeeping even
    // for an empty vector. The logical payload still has no allocated elements.
    check(empty.empty() && empty.capacity() == 0, "BZZ termination allocated an output payload");
  }

  check(emptyContext.memory.used() == 0, "BZZ empty result retained its memory-resource allocations");

  constexpr std::array<std::uint8_t, 8> OVERSIZED{};
  Context oversized({}, 1024, 100, 1);

  rejects(
    [&] {
      decodeBzz(OVERSIZED, oversized, std::numeric_limits<std::size_t>::max());
    },
    ErrorCode::LIMIT_EXCEEDED, "BZZ accepted a block beyond its format limit");
  check(oversized.memory.used() == 0, "BZZ retained allocations after rejecting its oversized header");

  constexpr std::array<std::uint8_t, 8> BLOCK_100{0xff, 0xff, 0x9b, 0xff, 0xff, 0xff, 0xff, 0xff};
  Context outputLimit({}, 10000, 10000, 1);

  rejects(
    [&] {
      decodeBzz(BLOCK_100, outputLimit, 20);
    },
    ErrorCode::LIMIT_EXCEEDED, "BZZ ignored the caller's expanded-output bound");
  check(outputLimit.memory.used() == 0, "BZZ retained allocations after rejecting its output limit");

  Context memoryLimit({}, 16, 10000, 1);

  rejects(
    [&] {
      decodeBzz(BLOCK_100, memoryLimit, 100);
    },
    ErrorCode::LIMIT_EXCEEDED, "BZZ ignored the shared allocation budget");
  check(memoryLimit.memory.used() == 0, "BZZ retained allocations after a failed reservation");

  Context workLimit({}, 10000, 4, 1);

  rejects(
    [&] {
      decodeBzz(EMPTY, workLimit, 100);
    },
    ErrorCode::LIMIT_EXCEEDED, "BZZ ignored its work limit");

  std::stop_source stop;

  stop.request_stop();

  Context cancelled(stop.get_token(), 10000, 10000, 1);

  rejects(
    [&] {
      decodeBzz(EMPTY, cancelled, 100);
    },
    ErrorCode::IO_ERROR, "BZZ ignored cancellation");
}

void allocatorContracts() {
  MemoryBudget first(32), second(16), tiny(1);

  {
    Vector<std::uint8_t> source(&first);
    source.assign({1, 2, 3, 4});
    Vector<std::uint8_t> target(&second);
    target = source;
    check(target == source && target.get_allocator().memory() == &second,
          "Copy assignment changed the destination allocation resource");
    target = std::move(source);
    check(target.size() == 4 && target[3] == 4 && target.get_allocator().memory() == &second,
          "Cross-resource move changed the destination allocation resource");
    Vector<std::uint8_t> peer(&second);
    peer.swap(target);
    check(peer.size() == 4 && peer.get_allocator().memory() == &second, "Same-resource swap lost the output storage");
  }

  check(first.used() == 0 && second.used() == 0, "Container transfer retained allocations");

  {
    // Checked-iterator bookkeeping must not turn a small data limit into a
    // throwing noexcept container constructor. Buffer growth still fails.
    Vector<std::uint8_t> output(&tiny);
    rejects(
      [&] {
        output.resize(2);
      },
      ErrorCode::LIMIT_EXCEEDED, "Container growth ignored the configured backing-storage bound");
    check(output.empty(), "Rejected growth published a partial buffer");
  }

  check(tiny.used() == 0, "Low-budget unwind retained container allocations");
}

} // namespace

int main() {
  try {
    allocatorContracts();
    rawBitTrace();
    adaptiveDecisionTrace();
    exhaustionAndLimits();
    bzzOriginalByte();
    bzzTerminationAndAdmission();
    boundedArbitraryBlocks();
    std::cout << "DjVu ZP/BZZ contracts passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
