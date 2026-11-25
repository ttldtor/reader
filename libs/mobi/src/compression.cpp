// Copyright (c) 2026 ttldtor.
// Copyright (c) 2022 John Factotum.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// Adapted portions: see ../NOTICE.md and ../licenses/foliate-js-LICENSE.txt.

#include "detail.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <optional>

// HUFF/CDIC and PalmDOC algorithms adapted from foliate-js mobi.js.
// MIT License
// Copyright (c) 2022 John Factotum
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

namespace mobi::detail {
namespace {
constexpr std::uint16_t PLAIN = 1;
constexpr std::uint16_t PALMDOC = 2;
constexpr std::uint16_t HUFF_CDIC = 17480;

bool magic(std::span<const std::uint8_t> bytes, std::string_view expected) {
  return bytes.size() >= expected.size() && std::equal(expected.begin(), expected.end(), bytes.begin());
}

void append(Bytes &output, std::span<const std::uint8_t> bytes, Budget &budget) {
  budget.addExpanded(bytes.size());
  budget.addWork(bytes.size());
  output.insert(output.end(), bytes.begin(), bytes.end());
}

Bytes palmDoc(std::span<const std::uint8_t> bytes, Budget &budget) {
  Bytes output;

  for (std::size_t offset = 0; offset < bytes.size();) {
    budget.addWork();

    const auto byte = bytes[offset++];

    if (byte >= 1 && byte <= 8) {
      append(output, slice(bytes, offset, byte), budget);
      offset += byte;
    } else if (byte <= 0x7f) {
      append(output, std::span(&byte, 1), budget);
    } else if (byte <= 0xbf) {
      const auto pair = (static_cast<unsigned>(byte) << 8) | slice(bytes, offset++, 1)[0];
      const auto distance = (pair & 0x3fff) >> 3;
      const auto length = (pair & 7) + 3;

      if (distance == 0 || distance > output.size()) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid PalmDOC back-reference distance");
      }

      budget.addExpanded(length);
      budget.addWork(length);

      // Overlap is intentional: newly appended bytes are available to this copy.
      for (unsigned index = 0; index < length; ++index) {
        output.push_back(output[output.size() - distance]);
      }
    } else {
      const std::array<std::uint8_t, 2> pair{32, static_cast<std::uint8_t>(byte ^ 0x80)};

      append(output, pair, budget);
    }
  }

  return output;
}

class HuffDecoder {
  struct Entry {
    std::span<const std::uint8_t> encoded;
    Bytes decoded;
    enum class State {
      ENCODED,
      VISITING,
      DECODED
    } state{State::ENCODED};
    bool literal{};
  };

  Context &context_;
  std::array<std::uint32_t, 256> prefixes_{};
  std::array<std::pair<std::uint32_t, std::uint32_t>, 33> lengths_{};
  std::vector<Entry> dictionary_;

  static std::uint32_t peek(std::span<const std::uint8_t> bytes, std::size_t bit) {
    std::uint32_t value = 0;

    for (unsigned index = 0; index < 32; ++index) {
      value <<= 1;

      const auto position = checkedAdd(bit, index);

      if (position / 8 < bytes.size()) {
        value |= (bytes[position / 8] >> (7 - position % 8)) & 1;
      }
    }

    return value;
  }

  std::span<const std::uint8_t> entry(std::size_t index, std::size_t depth) {
    if (index >= dictionary_.size()) {
      throw Error(ErrorCode::INVALID_DATA, "HUFF code exceeds CDIC dictionary");
    }

    auto &value = dictionary_[index];

    if (value.literal) {
      return value.encoded;
    }

    if (value.state == Entry::State::VISITING) {
      throw Error(ErrorCode::INVALID_DATA, "Cyclic HUFF dictionary");
    }

    if (value.state == Entry::State::DECODED) {
      return value.decoded;
    }

    if (depth >= context_.budget.limits.maxRecursionDepth) {
      throw Error(ErrorCode::LIMIT_EXCEEDED, "HUFF dictionary recursion limit exceeded");
    }

    value.state = Entry::State::VISITING;
    value.decoded = decode(value.encoded, depth + 1);
    value.state = Entry::State::DECODED;

    return value.decoded;
  }

public:
  explicit HuffDecoder(Context &context) : context_(context) {
    const auto start = context.field(112);
    const auto count = context.field(116, 0);

    if (count < 2 || count > context.records.size() || start == NO_RECORD) {
      throw Error(ErrorCode::INVALID_DATA, "Missing HUFF/CDIC records");
    }

    const auto huff = context.record(start);

    if (!magic(huff, "HUFF") || u32(huff, 4) < 24) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid HUFF header");
    }

    const auto huffHeaderLength = u32(huff, 4);
    const auto prefixOffset = u32(huff, 8);
    const auto lengthOffset = u32(huff, 12);

    slice(huff, 0, huffHeaderLength);

    if (prefixOffset < huffHeaderLength || lengthOffset < huffHeaderLength) {
      throw Error(ErrorCode::INVALID_DATA, "HUFF tables overlap their header");
    }

    slice(huff, prefixOffset, prefixes_.size() * 4);
    slice(huff, lengthOffset, 32 * 8);
    context.budget.addWork(prefixes_.size() + 32);

    for (std::size_t index = 0; index < prefixes_.size(); ++index) {
      prefixes_[index] = u32(huff, prefixOffset + index * 4);

      const auto length = prefixes_[index] & 31;

      if (length == 0) {
        throw Error(ErrorCode::INVALID_DATA, "Zero HUFF code length");
      }
    }

    for (std::size_t index = 1; index <= 32; ++index) {
      lengths_[index] = {u32(huff, lengthOffset + (index - 1) * 8), u32(huff, lengthOffset + (index - 1) * 8 + 4)};
    }

    std::size_t total = 0;

    for (std::size_t index = 1; index < count; ++index) {
      const auto cdic = context.record(checkedAdd(start, index));

      if (!magic(cdic, "CDIC")) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid CDIC header");
      }

      const auto headerLength = u32(cdic, 4);
      const auto declaredTotal = u32(cdic, 8);
      const auto codeLength = u32(cdic, 12);

      if (headerLength < 16 || codeLength > 16 || declaredTotal == 0 || (index != 1 && declaredTotal != total) ||
          dictionary_.size() >= declaredTotal) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid CDIC dictionary dimensions");
      }

      total = declaredTotal;

      const auto entries = std::min<std::size_t>(std::size_t{1} << codeLength, total - dictionary_.size());
      const auto data = slice(cdic, headerLength, cdic.size() - std::min<std::size_t>(headerLength, cdic.size()));

      slice(data, 0, entries * 2);
      context.budget.addEntries(entries);
      context.budget.addWork(entries);

      for (std::size_t item = 0; item < entries; ++item) {
        const auto offset = u16(data, item * 2);

        if (offset < entries * 2) {
          throw Error(ErrorCode::INVALID_DATA, "CDIC entry overlaps its offset table");
        }

        const auto descriptor = u16(data, offset);
        const auto encoded = slice(data, checkedAdd(offset, 2), descriptor & 0x7fff);

        context.budget.addExpanded(encoded.size());
        dictionary_.push_back({encoded, {}, Entry::State::ENCODED, (descriptor & 0x8000) != 0});
      }
    }

    if (dictionary_.size() != total) {
      throw Error(ErrorCode::INVALID_DATA, "Incomplete CDIC dictionary");
    }
  }

  Bytes decode(std::span<const std::uint8_t> bytes, std::size_t depth = 0) {
    Bytes output;

    const auto bitLength = checkedAdd(bytes.size(), bytes.size());

    // Multiplication is checked without relying on a platform's size_t width.
    if (bitLength > std::numeric_limits<std::size_t>::max() / 4) {
      throw Error(ErrorCode::INVALID_DATA, "HUFF bit length overflow");
    }

    const auto bitsTotal = bitLength * 4;

    for (std::size_t position = 0; position < bitsTotal;) {
      context_.budget.addWork(32);

      const auto bits = peek(bytes, position);
      const auto prefix = prefixes_[bits >> 24];
      auto length = prefix & 31;
      auto maximum = prefix >> 8;

      if ((prefix & 0x80) == 0) {
        while (length <= 32 && (bits >> (32 - length)) < lengths_[length].first) {
          ++length;
        }

        if (length > 32) {
          throw Error(ErrorCode::INVALID_DATA, "Invalid HUFF code");
        }

        maximum = lengths_[length].second;
      }

      if (length > bitsTotal - position) {
        break; // The final byte may contain fewer padding bits than a full code.
      }

      const auto code = bits >> (32 - length);

      if (code > maximum) {
        throw Error(ErrorCode::INVALID_DATA, "HUFF code exceeds code range");
      }

      position += length;
      append(output, entry(maximum - code, depth), context_.budget);
    }

    return output;
  }
};

std::span<const std::uint8_t> removeTrailing(std::span<const std::uint8_t> bytes, std::uint32_t flags) {
  const auto entries = std::popcount(flags >> 1);

  for (int entry = 0; entry < entries; ++entry) {
    std::size_t length = 0;
    unsigned shift = 0;
    bool found = false;
    std::size_t encodedLength = 0;

    for (std::size_t count = 0; count < 4 && count < bytes.size(); ++count) {
      const auto byte = bytes[bytes.size() - count - 1];

      length |= static_cast<std::size_t>(byte & 0x7f) << shift;
      shift += 7;

      if (byte & 0x80) {
        found = true;
        encodedLength = count + 1;

        break;
      }
    }

    if (!found || length < encodedLength || length > bytes.size()) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid MOBI trailing entry length");
    }

    bytes = bytes.first(bytes.size() - length);
  }

  if (flags & 1) {
    if (bytes.empty()) {
      throw Error(ErrorCode::INVALID_DATA, "Missing MOBI multibyte trailer");
    }

    const auto length = (bytes.back() & 3) + 1;

    if (static_cast<std::size_t>(length) > bytes.size()) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid MOBI multibyte trailer");
    }

    bytes = bytes.first(bytes.size() - length);
  }

  return bytes;
}
} // namespace

void loadText(Context &context) {
  const auto compression = u16(context.header, 0);
  const auto textLength = u32(context.header, 4);
  const auto trailingFlags = context.field(240, 0);

  if (compression != PLAIN && compression != PALMDOC && compression != HUFF_CDIC) {
    throw Error(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported MOBI compression");
  }

  if (textLength > context.budget.limits.maxExpandedBytes) {
    throw Error(ErrorCode::LIMIT_EXCEEDED, "MOBI declared text exceeds expansion limit");
  }

  // The dictionary is parse-call-local; cached expansions cannot outlive the input.
  std::optional<HuffDecoder> huff;

  if (compression == HUFF_CDIC) {
    huff.emplace(context);
  }

  for (std::size_t index = 1; index <= context.textRecords; ++index) {
    const auto record = removeTrailing(context.record(index), trailingFlags);

    if (compression == PLAIN) {
      append(context.text, record, context.budget);
    } else {
      auto expanded = compression == PALMDOC ? palmDoc(record, context.budget) : huff->decode(record);

      // Decoded bytes were already charged by their decompressor.
      context.text.insert(context.text.end(), expanded.begin(), expanded.end());
    }
  }

  if (context.text.size() < textLength) {
    throw Error(ErrorCode::INVALID_DATA, "MOBI text is shorter than its declared length");
  }

  // PalmDOC length bounds the main flow. A declared multi-flow KF8 FDST can
  // address auxiliary bytes beyond it; those bytes were budgeted before retention.
  const auto flowCount = context.field(196, 0);
  const auto multipleFlows = context.version >= 8 && flowCount > 1 && flowCount != NO_RECORD;

  if (!multipleFlows) {
    context.text.resize(textLength);
  }
}
} // namespace mobi::detail
