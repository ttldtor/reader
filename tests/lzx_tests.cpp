// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
// Original synthetic LZX vectors; no third-party tests or fixtures are incorporated.
// Run lzx_tests without arguments for bounded original regressions. Optional whole-section oracle mode:
// lzx_tests compressed.bin decoded-oracle.bin offsets-le64.bin output-bytes reset-frames window-bytes
// Inputs are private binary fixtures; the optional offset file contains little-endian uint64_t offsets.
// Exit 0 means all comparisons passed; exit 1 reports a decoding or comparison failure to stderr.
// The test executable reads fixtures synchronously, writes only diagnostics and creates no processes.

#include "chm/lzx.hpp"
#include "reader/document.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

using namespace reader;
using namespace reader::formats::chm;

namespace {
using Bytes = std::vector<std::byte>;
constexpr LzxLimits LIMITS{4 * 1024 * 1024, 4 * 1024 * 1024, 2 * 1024 * 1024, 100 * 1024 * 1024};

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class BitWriter {
public:
  void bits(std::uint32_t value, unsigned count) {
    for (unsigned bit = count; bit != 0; --bit) {
      word_ = (word_ << 1) | ((value >> (bit - 1)) & 1U);
      ++used_;

      if (used_ == 16) {
        flush();
      }
    }
  }

  void padding(bool atLeastOne = false) {
    if (used_ != 0 || atLeastOne) {
      bits(0, 16 - used_);
    }
  }

  void dword(std::uint32_t value) {
    for (unsigned byte = 0; byte < 4; ++byte) {
      data.push_back(static_cast<std::byte>((value >> (byte * 8)) & 255));
    }
  }

  void raw(std::span<const std::byte> bytes) {
    data.insert(data.end(), bytes.begin(), bytes.end());
  }

  Bytes finish() {
    padding();

    return data;
  }

  Bytes data;

private:
  void flush() {
    data.push_back(static_cast<std::byte>(word_ & 255));
    data.push_back(static_cast<std::byte>(word_ >> 8));
    word_ = 0;
    used_ = 0;
  }

  std::uint32_t word_{};
  unsigned used_{};
};

void streamHeader(BitWriter &writer, std::uint32_t intelSize = 0) {
  writer.bits(intelSize != 0, 1);

  if (intelSize != 0) {
    writer.bits(intelSize >> 16, 16);
    writer.bits(intelSize & 65535, 16);
  }
}

void blockHeader(BitWriter &writer, unsigned type, unsigned length) {
  writer.bits(type, 3);
  writer.bits(length >> 8, 16);
  writer.bits(length & 255, 8);
}

void uncompressed(BitWriter &writer, std::span<const std::byte> bytes) {
  blockHeader(writer, 3, static_cast<unsigned>(bytes.size()));
  writer.padding(true);
  writer.dword(1);
  writer.dword(1);
  writer.dword(1);
  writer.raw(bytes);

  if ((bytes.size() & 1U) != 0) {
    writer.data.push_back(std::byte{});
  }
}

void lengths(BitWriter &writer, unsigned count, unsigned previous, unsigned next) {
  // Twenty fixed five-bit pretree codes allow direct encoding of every length delta.
  for (unsigned symbol = 0; symbol < 20; ++symbol) {
    writer.bits(5, 4);
  }

  for (unsigned symbol = 0; symbol < count; ++symbol) {
    writer.bits((previous + 17 - next) % 17, 5);
  }
}

void compressedHeader(BitWriter &writer, unsigned type, unsigned length, bool previous = false) {
  blockHeader(writer, type, length);

  if (type == 2) {
    for (unsigned symbol = 0; symbol < 8; ++symbol) {
      writer.bits(3, 3);
    }
  }

  lengths(writer, 256, previous ? 9 : 0, 9);
  lengths(writer, 240, previous ? 9 : 0, 9);
  lengths(writer, 249, previous ? 8 : 0, 8);
}

void literal(BitWriter &writer, unsigned value) {
  writer.bits(value, 9);
}

void match(BitWriter &writer, unsigned slot, unsigned length, unsigned footer = 0, bool aligned = false) {
  const auto primary = std::min(length - 2, 7U);

  writer.bits(256 + slot * 8 + primary, 9);

  if (primary == 7) {
    writer.bits(length - 9, 8);
  }

  if (slot > 2) {
    const auto extra = slot / 2 - 1;

    if (aligned && extra >= 3) {
      writer.bits(footer >> 3, extra - 3);
      writer.bits(footer & 7, 3);
    } else {
      writer.bits(footer, extra);
    }
  }
}

Bytes decode(const Bytes &input, std::uint64_t length, std::span<const std::uint64_t> offsets,
             unsigned resetInterval = 2, LzxLimits limits = LIMITS, std::stop_token stop = {}) {
  return decodeLzx(input, {offsets, length, resetInterval, 32768}, limits, stop);
}

template <typename Function> void error(ErrorCode expected, Function function) {
  try {
    function();
  } catch (const ReaderError &failure) {
    check(failure.code == expected, "wrong ReaderError category");

    return;
  }

  throw std::runtime_error("expected ReaderError was not thrown");
}

void basicBlocks() {
  const std::array<std::uint64_t, 1> offsets{0};
  const Bytes abc{std::byte{'a'}, std::byte{'b'}, std::byte{'c'}};
  BitWriter raw;

  streamHeader(raw);
  uncompressed(raw, abc);
  check(decode(raw.finish(), 3, offsets) == abc, "uncompressed abc differs");

  for (unsigned type : {1U, 2U}) {
    BitWriter writer;
    Bytes expected;

    streamHeader(writer);
    compressedHeader(writer, type, 31);

    for (unsigned value = 'A'; value <= 'H'; ++value) {
      literal(writer, value);
      expected.push_back(static_cast<std::byte>(value));
    }

    match(writer, 3, 8);
    expected.insert(expected.end(), 8, std::byte{'H'});
    match(writer, 4, 3);
    expected.insert(expected.end(), 3, std::byte{'H'});
    match(writer, 1, 2);
    expected.insert(expected.end(), 2, std::byte{'H'});
    match(writer, 2, 2);
    expected.insert(expected.end(), 2, std::byte{'H'});
    match(writer, 8, 8, 0, type == 2); // Offset 14 exercises the aligned three-bit footer.
    expected.insert(expected.end(), 8, std::byte{'H'});
    check(decode(writer.finish(), expected.size(), offsets) == expected, "compressed matches differ");
  }

  BitWriter deltas;

  streamHeader(deltas);
  compressedHeader(deltas, 1, 1);
  literal(deltas, 'A');
  compressedHeader(deltas, 1, 1, true);
  literal(deltas, 'B');
  check(decode(deltas.finish(), 2, offsets) == Bytes({std::byte{'A'}, std::byte{'B'}}), "tree deltas differ");
}

void repeatedFrame(BitWriter &writer, unsigned count, bool firstLiteral) {
  if (firstLiteral) {
    literal(writer, 'A');
    --count;
  }

  while (count != 0) {
    const auto length = std::min(count, 257U);

    if (length == 1) {
      literal(writer, 'A');
    } else {
      match(writer, 0, length);
    }

    count -= length;
  }
}

void frameState() {
  BitWriter first;
  BitWriter second;

  streamHeader(first);
  compressedHeader(first, 1, 65536);
  repeatedFrame(first, 32768, true);
  repeatedFrame(second, 32768, false);

  auto input = first.finish();
  const std::array<std::uint64_t, 2> offsets{0, input.size()};
  const auto tail = second.finish();

  input.insert(input.end(), tail.begin(), tail.end());
  check(decode(input, 65536, offsets) == Bytes(65536, std::byte{'A'}), "block spanning frames differs");

  BitWriter resetFirst;
  BitWriter resetSecond;
  const Bytes history(32768, std::byte{'Z'});

  streamHeader(resetFirst);
  uncompressed(resetFirst, history);
  streamHeader(resetSecond);
  compressedHeader(resetSecond, 1, 16);
  match(resetSecond, 0, 16);
  input = resetFirst.finish();

  const std::array<std::uint64_t, 2> resetOffsets{0, input.size()};
  const auto resetTail = resetSecond.finish();

  input.insert(input.end(), resetTail.begin(), resetTail.end());
  check(decode(input, 32784, resetOffsets, 1) == Bytes(32784, std::byte{'Z'}), "history lost across reset");
}

void e8History() {
  // An E8 operand transformed in frame one must remain raw when referenced by frame two.
  Bytes raw(32768, std::byte{});

  raw[32740] = std::byte{0xe8};
  raw[32741] = std::byte{100};

  BitWriter first;
  BitWriter second;

  streamHeader(first, 100000);
  uncompressed(first, raw);
  compressedHeader(second, 1, 20);
  match(second, 9, 20, 6); // Slot 9 base 24 - 2 + 6 = 28; source begins at E8.

  auto input = first.finish();
  const std::array<std::uint64_t, 2> offsets{0, input.size()};
  const auto tail = second.finish();

  input.insert(input.end(), tail.begin(), tail.end());

  const auto output = decode(input, 32788, offsets);
  const auto expected = static_cast<std::uint32_t>(100 - 32768);

  check(output[32768] == std::byte{0xe8}, "cross-frame E8 opcode differs");

  for (unsigned byte = 0; byte < 4; ++byte) {
    check(output[32769 + byte] == static_cast<std::byte>((expected >> (8 * byte)) & 255),
          "translated history was reused instead of raw history");
  }
}

void failures() {
  const std::array<std::uint64_t, 1> offsets{0};
  BitWriter writer;
  const Bytes abc{std::byte{'a'}, std::byte{'b'}, std::byte{'c'}};

  streamHeader(writer);
  uncompressed(writer, abc);

  const auto input = writer.finish();

  for (std::size_t length = 0; length < input.size(); ++length) {
    const Bytes truncated(input.begin(), input.begin() + static_cast<std::ptrdiff_t>(length));

    error(ErrorCode::INVALID_DOCUMENT, [&] {
      decode(truncated, 3, offsets);
    });
  }

  auto limits = LIMITS;

  limits.maxOutputBytes = 2;
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    decode(input, 3, offsets, 2, limits);
  });
  limits = LIMITS;
  limits.maxWindowBytes = 32767;
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    decode(input, 3, offsets, 2, limits);
  });
  limits = LIMITS;
  limits.maxInputBytes = input.size() - 1;
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    decode(input, 3, offsets, 2, limits);
  });
  limits = LIMITS;
  limits.maxWorkUnits = 1;
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    decode(input, 3, offsets, 2, limits);
  });

  std::stop_source source;

  source.request_stop();
  error(ErrorCode::IO_ERROR, [&] {
    decode(input, 3, offsets, 2, LIMITS, source.get_token());
  });
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decode(input, 3, offsets, 0);
  });

  BitWriter invalidMatch;

  streamHeader(invalidMatch);
  compressedHeader(invalidMatch, 1, 2);
  match(invalidMatch, 0, 2);
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decode(invalidMatch.finish(), 2, offsets);
  });

  BitWriter crossing;

  streamHeader(crossing);
  compressedHeader(crossing, 1, 3);
  literal(crossing, 'A');
  match(crossing, 0, 3);
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decode(crossing.finish(), 3, offsets);
  });
}

void malformedTreesAndFrames() {
  const std::array<std::uint64_t, 1> offsets{0};

  BitWriter oversubscribed;

  streamHeader(oversubscribed);
  blockHeader(oversubscribed, 1, 1);

  for (unsigned symbol = 0; symbol < 20; ++symbol) {
    oversubscribed.bits(1, 4);
  }

  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decode(oversubscribed.finish(), 1, offsets);
  });

  BitWriter runOverflow;

  streamHeader(runOverflow);
  blockHeader(runOverflow, 1, 1);

  for (unsigned symbol = 0; symbol < 20; ++symbol) {
    runOverflow.bits(5, 4);
  }

  for (unsigned run = 0; run < 5; ++run) {
    runOverflow.bits(18, 5);
    runOverflow.bits(31, 5); // Five runs of 51 leave a single alphabet entry.
  }

  runOverflow.bits(17, 5);
  runOverflow.bits(0, 4); // A four-entry run cannot fit into that final entry.
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decode(runOverflow.finish(), 1, offsets);
  });

  BitWriter invalidDelta;

  streamHeader(invalidDelta);
  blockHeader(invalidDelta, 1, 1);

  for (unsigned symbol = 0; symbol < 20; ++symbol) {
    invalidDelta.bits(5, 4);
  }

  invalidDelta.bits(19, 5);
  invalidDelta.bits(0, 1);
  invalidDelta.bits(17, 5);
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decode(invalidDelta.finish(), 1, offsets);
  });

  BitWriter crossing;

  streamHeader(crossing);
  compressedHeader(crossing, 1, 65536);
  repeatedFrame(crossing, 32767, true);
  match(crossing, 0, 2);

  auto input = crossing.finish();
  const std::array<std::uint64_t, 2> frameOffsets{0, input.size()};

  input.insert(input.end(), 2, std::byte{});
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decode(input, 65536, frameOffsets);
  });

  // A final declared section tail may stop inside a match in its padded physical frame.
  BitWriter terminal;

  streamHeader(terminal);
  compressedHeader(terminal, 1, 10);
  literal(terminal, 'A');
  match(terminal, 0, 9);
  check(decode(terminal.finish(), 2, offsets) == Bytes(2, std::byte{'A'}), "terminal padded match rejected");

  BitWriter raw;
  const Bytes content{std::byte{'X'}, std::byte{'Y'}};

  streamHeader(raw);
  uncompressed(raw, content);

  const auto valid = raw.finish();
  const std::array<std::uint64_t, 1> oddOffset{1};
  const std::array<std::uint64_t, 2> duplicate{0, 0};

  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decode(valid, 2, oddOffset);
  });
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decode(valid, 65536, duplicate);
  });
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    decodeLzx(valid, {offsets, 2, 2, 49152}, LIMITS);
  });

  for (unsigned bits = 15; bits <= 21; ++bits) {
    check(decodeLzx(valid, {offsets, 2, 2, 1U << bits}, LIMITS) == content, "valid window exponent rejected");
  }
}

void boundedMutations() {
  const std::array<std::uint64_t, 1> offsets{0};
  BitWriter writer;

  streamHeader(writer);
  compressedHeader(writer, 1, 64);
  repeatedFrame(writer, 64, true);

  const auto original = writer.finish();
  auto limits = LIMITS;

  limits.maxWorkUnits = 100000;

  for (std::size_t length = 0; length < original.size(); ++length) {
    const Bytes truncated(original.begin(), original.begin() + static_cast<std::ptrdiff_t>(length));

    error(ErrorCode::INVALID_DOCUMENT, [&] {
      decode(truncated, 64, offsets, 2, limits);
    });
  }

  std::uint32_t random = 0x68a521bU;

  for (unsigned iteration = 0; iteration < 2000; ++iteration) {
    auto input = original;

    random = random * 1664525U + 1013904223U;

    const auto position = random % input.size();

    random = random * 1664525U + 1013904223U;
    input[position] ^= static_cast<std::byte>(1U << (random % 8));

    try {
      const auto output = decode(input, 64, offsets, 2, limits);

      check(output.size() == 64, "mutation published a partial section");
    } catch (const ReaderError &failure) {
      check(failure.code == ErrorCode::INVALID_DOCUMENT || failure.code == ErrorCode::LIMIT_EXCEEDED,
            "mutation returned an unrelated error");
    }
  }
}

Bytes readFile(const char *path) {
  std::ifstream input(path, std::ios::binary);

  check(input.good(), "cannot read oracle fixture");

  std::vector<char> chars((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  Bytes bytes(chars.size());

  std::transform(chars.begin(), chars.end(), bytes.begin(), [](char value) {
    return static_cast<std::byte>(value);
  });

  return bytes;
}
} // namespace

int main(int argc, char **argv) {
  try {
    if (argc == 7) {
      const auto input = readFile(argv[1]);
      const auto oracle = readFile(argv[2]);
      const auto table = readFile(argv[3]);
      std::vector<std::uint64_t> offsets;

      check(table.size() % 8 == 0, "invalid fixture offsets");

      for (std::size_t position = 0; position < table.size(); position += 8) {
        std::uint64_t offset = 0;

        for (unsigned byte = 0; byte < 8; ++byte) {
          offset |= std::to_integer<std::uint64_t>(table[position + byte]) << (byte * 8);
        }

        offsets.push_back(offset);
      }

      const LzxResetTable metadata{offsets, std::stoull(argv[4]), static_cast<unsigned>(std::stoul(argv[5])),
                                   static_cast<unsigned>(std::stoul(argv[6]))};
      const auto output = decodeLzx(input, metadata, LIMITS);

      check(output == oracle, "real CHM section differs from oracle");
      std::cout << "PASS real CHM section: " << output.size() << " bytes\n";

      return 0;
    }

    basicBlocks();
    frameState();
    e8History();
    failures();
    malformedTreesAndFrames();
    boundedMutations();
    std::cout << "PASS original LZX blocks, repeated offsets, frame/reset state, raw E8 history, errors and limits\n";

    return 0;
  } catch (const std::exception &failure) {
    std::cerr << failure.what() << '\n';

    return 1;
  }
}