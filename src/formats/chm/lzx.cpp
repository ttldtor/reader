// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// CHM framing and LZX behavior adapted from CHMate, copyright (c) 2026 Roman Chojnacki.
// Reference: Alpaq92/CHMate, commit 03cd69876e2efafc929a699fba3065c406df2786, src/chm/lzx.js.
// The accompanying upstream MIT notice must be retained with distributions.
// Coding structures: Microsoft [MS-PATCH], sections 2.2 and 2.3 (non-delta LZX subset).

#include "lzx.hpp"

#include "reader/document.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <string>

namespace reader::formats::chm {
namespace {
constexpr std::size_t FRAME_BYTES = 32768;
constexpr std::size_t MAX_MAIN_SYMBOLS = 656;
constexpr std::size_t LENGTH_SYMBOLS = 249;
constexpr unsigned MAX_CODE_BITS = 16;
constexpr std::uint32_t MAX_WINDOW_BYTES = 1U << 21;

[[noreturn]] void invalid(const char *message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string("CHM LZX: ") + message);
}

class WorkBudget {
public:
  WorkBudget(std::uint64_t remaining, std::stop_token stop) : remaining_(remaining), stop_(stop) {
  }

  void spend(std::uint64_t amount = 1) {
    if (stop_.stop_requested()) {
      throw ReaderError(ErrorCode::IO_ERROR, "CHM LZX: decoding cancelled");
    }

    if (amount > remaining_) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CHM LZX: decoding work limit exceeded");
    }

    remaining_ -= amount;
  }

private:
  std::uint64_t remaining_;
  std::stop_token stop_;
};

// Loading exactly one word at a time avoids speculative reads beyond a CHM frame.
class BitReader {
public:
  BitReader(std::span<const std::byte> bytes, WorkBudget &work) : bytes_(bytes), work_(work) {
  }

  std::uint32_t readBits(unsigned count) {
    std::uint32_t value = 0;

    work_.spend(count);

    for (unsigned bit = 0; bit < count; ++bit) {
      if (remaining_ == 0) {
        require(2);
        word_ =
          static_cast<std::uint32_t>(byteAt(position_)) | (static_cast<std::uint32_t>(byteAt(position_ + 1)) << 8);
        position_ += 2;
        remaining_ = 16;
      }

      --remaining_;
      value = (value << 1) | ((word_ >> remaining_) & 1U);
    }

    return value;
  }

  void startRaw() {
    // The uncompressed header has 1..16 padding bits, including a full word when already aligned.
    if (remaining_ == 0) {
      require(2);
      position_ += 2;
    }

    remaining_ = 0;
  }

  std::uint32_t rawDword() {
    require(4);

    std::uint32_t value = 0;

    for (unsigned byte = 0; byte < 4; ++byte) {
      value |= static_cast<std::uint32_t>(byteAt(position_++)) << (byte * 8);
    }

    work_.spend(4);

    return value;
  }

  std::byte rawByte() {
    require(1);

    return bytes_[position_++];
  }

  void skipRawPadding() {
    require(1);
    ++position_;
  }

private:
  unsigned byteAt(std::size_t index) const {
    return std::to_integer<unsigned>(bytes_[index]);
  }

  void require(std::size_t count) const {
    if (count > bytes_.size() - position_) {
      invalid("truncated compressed frame");
    }
  }

  std::span<const std::byte> bytes_;
  WorkBudget &work_;
  std::size_t position_{};
  std::uint32_t word_{};
  unsigned remaining_{};
};

struct HuffmanTree {
  std::array<unsigned, MAX_CODE_BITS + 1> counts{};
  std::array<unsigned, MAX_MAIN_SYMBOLS> symbols{};

  void build(std::span<const std::uint8_t> lengths, WorkBudget &work) {
    counts.fill(0);
    work.spend(lengths.size());

    for (auto length : lengths) {
      if (length > MAX_CODE_BITS) {
        invalid("Huffman code length exceeds 16 bits");
      }

      if (length != 0) {
        ++counts[length];
      }
    }

    unsigned available = 1;
    std::array<unsigned, MAX_CODE_BITS + 1> next{};

    for (unsigned length = 1; length <= MAX_CODE_BITS; ++length) {
      available *= 2;

      if (counts[length] > available) {
        invalid("oversubscribed Huffman tree");
      }

      available -= counts[length];
      next[length] = next[length - 1] + counts[length - 1];
    }

    for (unsigned symbol = 0; symbol < lengths.size(); ++symbol) {
      const auto length = lengths[symbol];

      if (length != 0) {
        symbols[next[length]++] = symbol;
      }
    }
  }

  unsigned decode(BitReader &reader) const {
    unsigned code = 0;
    unsigned first = 0;
    unsigned index = 0;

    for (unsigned length = 1; length <= MAX_CODE_BITS; ++length) {
      code = (code << 1) | reader.readBits(1);

      if (code >= first && code - first < counts[length]) {
        return symbols[index + code - first];
      }

      index += counts[length];
      first = (first + counts[length]) << 1;
    }

    invalid("invalid or empty Huffman code");
  }
};

void readLengths(BitReader &reader, std::span<std::uint8_t> lengths, WorkBudget &work) {
  std::array<std::uint8_t, 20> preLengths{};
  HuffmanTree pretree;

  for (auto &length : preLengths) {
    length = static_cast<std::uint8_t>(reader.readBits(4));
  }

  pretree.build(preLengths, work);

  std::size_t position = 0;

  while (position < lengths.size()) {
    auto symbol = pretree.decode(reader);
    unsigned run = 1;
    unsigned value = 0;

    if (symbol == 17) {
      run = reader.readBits(4) + 4;
    } else if (symbol == 18) {
      run = reader.readBits(5) + 20;
    } else {
      if (symbol == 19) {
        run = reader.readBits(1) + 4;
        symbol = pretree.decode(reader);

        if (symbol > 16) {
          invalid("invalid repeated code-length delta");
        }
      }

      value = (static_cast<unsigned>(lengths[position]) + 17 - symbol) % 17;
    }

    if (run > lengths.size() - position) {
      invalid("code-length run exceeds its alphabet");
    }

    work.spend(run);
    std::fill_n(lengths.begin() + static_cast<std::ptrdiff_t>(position), run, static_cast<std::uint8_t>(value));
    position += run;
  }
}

struct CodingState {
  std::array<std::uint8_t, MAX_MAIN_SYMBOLS> mainLengths{};
  std::array<std::uint8_t, LENGTH_SYMBOLS> lengthLengths{};
  HuffmanTree mainTree;
  HuffmanTree lengthTree;
  HuffmanTree alignedTree;
  std::array<std::uint32_t, 3> repeated{1, 1, 1};
  std::uint32_t blockRemaining{};
  std::uint32_t blockLength{};
  std::uint32_t intelSize{};
  std::uint64_t intelPosition{};
  unsigned blockType{};
  bool headerRead{};
  bool intelStarted{};
};

class Decoder {
public:
  Decoder(std::span<const std::byte> compressed, const LzxResetTable &reset, const LzxLimits &limits,
          std::stop_token stop)
      : compressed_(compressed), reset_(reset), work_(limits.maxWorkUnits, stop) {
    work_.spend(0);
    validate(limits);
    output_.resize(static_cast<std::size_t>(reset_.uncompressedBytes));
    window_.resize(reset_.windowBytes);
    mainSymbols_ = 256 + positionSlots() * 8;
  }

  std::vector<std::byte> decode() {
    for (std::size_t frame = 0; frame < reset_.frameOffsets.size(); ++frame) {
      if (frame % reset_.resetIntervalFrames == 0) {
        state_ = CodingState{};
      }

      const auto begin = static_cast<std::size_t>(reset_.frameOffsets[frame]);
      const auto end = frame + 1 < reset_.frameOffsets.size() ? static_cast<std::size_t>(reset_.frameOffsets[frame + 1])
                                                              : compressed_.size();
      const auto frameBytes = std::min(FRAME_BYTES, output_.size() - produced_);
      const auto frameStart = produced_;
      BitReader reader(compressed_.subspan(begin, end - begin), work_);

      decodeFrame(reader, frameBytes);
      translateE8(frameStart, frameBytes);
    }

    return std::move(output_);
  }

private:
  void validate(const LzxLimits &limits) {
    if (compressed_.size() > limits.maxInputBytes || reset_.uncompressedBytes > limits.maxOutputBytes ||
        reset_.uncompressedBytes > std::numeric_limits<std::size_t>::max() ||
        reset_.windowBytes > limits.maxWindowBytes) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CHM LZX: input, output or window limit exceeded");
    }

    if (reset_.windowBytes < FRAME_BYTES || reset_.windowBytes > MAX_WINDOW_BYTES ||
        !std::has_single_bit(reset_.windowBytes) || reset_.resetIntervalFrames == 0) {
      invalid("invalid window size or reset interval");
    }

    const auto frames = reset_.uncompressedBytes / FRAME_BYTES + (reset_.uncompressedBytes % FRAME_BYTES != 0);

    if (frames != reset_.frameOffsets.size() || (frames == 0 && !compressed_.empty())) {
      invalid("reset table does not cover the output section");
    }

    work_.spend(frames);

    for (std::size_t frame = 0; frame < reset_.frameOffsets.size(); ++frame) {
      const auto offset = reset_.frameOffsets[frame];

      if (offset >= compressed_.size() || (offset & 1U) != 0 || (frame == 0 && offset != 0) ||
          (frame != 0 && offset <= reset_.frameOffsets[frame - 1])) {
        invalid("invalid compressed frame offset");
      }
    }
  }

  unsigned positionSlots() const {
    const auto bits = std::bit_width(reset_.windowBytes) - 1;

    if (bits == 20) {
      return 42;
    }

    return bits == 21 ? 50 : bits * 2;
  }

  void startBlock(BitReader &reader) {
    state_.blockType = reader.readBits(3);
    state_.blockLength = reader.readBits(16) << 8;
    state_.blockLength |= reader.readBits(8);
    state_.blockRemaining = state_.blockLength;

    if (state_.blockRemaining == 0) {
      invalid("empty LZX block");
    }

    if (state_.blockType == 2) {
      std::array<std::uint8_t, 8> alignedLengths{};

      for (auto &length : alignedLengths) {
        length = static_cast<std::uint8_t>(reader.readBits(3));
      }

      state_.alignedTree.build(alignedLengths, work_);
    }

    if (state_.blockType == 1 || state_.blockType == 2) {
      auto mainLengths = std::span(state_.mainLengths).first(mainSymbols_);

      readLengths(reader, mainLengths.first(256), work_);
      readLengths(reader, mainLengths.subspan(256), work_);
      state_.mainTree.build(mainLengths, work_);
      state_.intelStarted = state_.intelStarted || mainLengths[0xe8] != 0;
      readLengths(reader, state_.lengthLengths, work_);
      state_.lengthTree.build(state_.lengthLengths, work_);

      return;
    }

    if (state_.blockType != 3) {
      invalid("invalid block type");
    }

    state_.intelStarted = true;
    reader.startRaw();

    for (auto &offset : state_.repeated) {
      offset = reader.rawDword();
    }
  }

  std::uint32_t matchOffset(BitReader &reader, unsigned slot) {
    if (slot <= 2) {
      const auto offset = state_.repeated[slot];

      if (slot != 0) {
        state_.repeated[slot] = state_.repeated[0];
        state_.repeated[0] = offset;
      }

      return offset;
    }

    // Each pair of position slots adds one extra bit, capped at 17 for the 2 MiB window.
    const auto extra = std::min(slot / 2 - 1, 17U);
    std::uint32_t base = 0;

    for (unsigned index = 0; index < slot; ++index) {
      const auto bits = index < 4 ? 0U : std::min(index / 2 - 1, 17U);

      base += 1U << bits;
    }

    std::uint32_t offset = base - 2;

    work_.spend(slot);

    if (state_.blockType == 2 && extra >= 3) {
      offset += reader.readBits(extra - 3) << 3;
      offset += state_.alignedTree.decode(reader);
    } else {
      offset += reader.readBits(extra);
    }

    state_.repeated[2] = state_.repeated[1];
    state_.repeated[1] = state_.repeated[0];
    state_.repeated[0] = offset;

    return offset;
  }

  void emit(std::byte value) {
    work_.spend();
    window_[produced_ % window_.size()] = value;
    output_[produced_++] = value;
  }

  void decodeFrame(BitReader &reader, std::size_t frameBytes) {
    if (!state_.headerRead) {
      if (reader.readBits(1) != 0) {
        state_.intelSize = reader.readBits(16) << 16;
        state_.intelSize |= reader.readBits(16);
      }

      state_.headerRead = true;
    }

    const auto frameEnd = produced_ + frameBytes;

    while (produced_ < frameEnd) {
      if (state_.blockRemaining == 0) {
        startBlock(reader);
      }

      if (state_.blockType == 3) {
        const auto count = std::min<std::size_t>(state_.blockRemaining, frameEnd - produced_);

        for (std::size_t byte = 0; byte < count; ++byte) {
          emit(reader.rawByte());
        }

        state_.blockRemaining -= static_cast<std::uint32_t>(count);

        if (state_.blockRemaining == 0 && (state_.blockLength & 1U) != 0) {
          reader.skipRawPadding();
        }

        continue;
      }

      const auto symbol = state_.mainTree.decode(reader);

      if (symbol < 256) {
        emit(static_cast<std::byte>(symbol));
        --state_.blockRemaining;

        continue;
      }

      const auto match = symbol - 256;
      auto length = match & 7U;

      if (length == 7) {
        length += state_.lengthTree.decode(reader);
      }

      length += 2;

      const auto offset = matchOffset(reader, match >> 3);

      if (offset == 0 || offset > window_.size() || offset > produced_) {
        invalid("match references outside initialized window history");
      }

      if (length > state_.blockRemaining || length > FRAME_BYTES - produced_ % FRAME_BYTES) {
        invalid("match crosses a block or 32 KiB frame boundary");
      }

      // CHM's declared section may end before its final padded 32 KiB frame does.
      // Only that terminal output tail can end inside a match; no subsequent frame needs its remainder.
      const auto count = std::min<std::size_t>(length, frameEnd - produced_);

      for (std::size_t byte = 0; byte < count; ++byte) {
        emit(window_[(produced_ - offset) % window_.size()]);
      }

      state_.blockRemaining -= static_cast<std::uint32_t>(count);
    }
  }

  void translateE8(std::size_t frameStart, std::size_t frameBytes) {
    const auto framePosition = state_.intelPosition;

    state_.intelPosition += frameBytes;

    if (state_.intelSize == 0 || !state_.intelStarted || frameBytes <= 10 || framePosition >= 0x40000000ULL) {
      return;
    }

    // The raw history ring stays unchanged; only the returned frame receives reversed E8 translation.
    for (std::size_t byte = 0; byte < frameBytes - 10; ++byte) {
      work_.spend();

      if (output_[frameStart + byte] != std::byte{0xe8}) {
        continue;
      }

      std::uint32_t encoded = 0;

      for (unsigned index = 0; index < 4; ++index) {
        encoded |= std::to_integer<std::uint32_t>(output_[frameStart + byte + 1 + index]) << (index * 8);
      }

      const auto value = static_cast<std::int64_t>(std::bit_cast<std::int32_t>(encoded));
      const auto position = static_cast<std::int64_t>(framePosition + byte);

      if (value >= -position && value < state_.intelSize) {
        const auto translated = static_cast<std::uint32_t>(value >= 0 ? value - position : value + state_.intelSize);

        for (unsigned index = 0; index < 4; ++index) {
          output_[frameStart + byte + 1 + index] = static_cast<std::byte>((translated >> (index * 8)) & 0xffU);
        }
      }

      byte += 4;
    }
  }

  std::span<const std::byte> compressed_;
  const LzxResetTable &reset_;
  WorkBudget work_;
  CodingState state_;
  std::vector<std::byte> output_;
  std::vector<std::byte> window_;
  std::size_t produced_{};
  unsigned mainSymbols_{};
};
} // namespace

std::vector<std::byte> decodeLzx(std::span<const std::byte> compressed, const LzxResetTable &reset,
                                 const LzxLimits &limits, std::stop_token stop) {
  return Decoder(compressed, reset, limits, stop).decode();
}
} // namespace reader::formats::chm