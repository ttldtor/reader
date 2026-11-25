// Copyright (c) 2026 ttldtor.
// Copyright (c) 2022 John Factotum.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// Adapted portions: see ../NOTICE.md and ../licenses/foliate-js-LICENSE.txt.

// Index decoding follows the MIT-licensed foliate-js implementation; see NOTICE.md.
#include "detail.hpp"

#include <algorithm>
#include <bit>
#include <set>

namespace mobi::detail {
namespace {
constexpr std::size_t INDEX_HEADER_SIZE = 56;
constexpr std::size_t TAGX_HEADER_SIZE = 12;
constexpr std::size_t CNCX_RECORD_STRIDE = 0x10000;

void requireMagic(std::span<const std::uint8_t> bytes, std::size_t offset, std::string_view magic) {
  const auto actual = slice(bytes, offset, magic.size());

  if (!std::equal(actual.begin(), actual.end(), magic.begin(), magic.end())) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid MOBI index signature");
  }
}

std::size_t multiplied(std::size_t count, std::size_t size) {
  if (size != 0 && count > std::numeric_limits<std::size_t>::max() / size) {
    throw Error(ErrorCode::INVALID_DATA, "MOBI index size overflow");
  }

  return count * size;
}

std::uint32_t readVariable(std::span<const std::uint8_t> bytes, std::size_t &position, Budget &budget) {
  std::uint32_t value{};

  for (unsigned count = 0; count < 5; ++count) {
    if (position >= bytes.size()) {
      throw Error(ErrorCode::INVALID_DATA, "Truncated MOBI index variable integer");
    }

    const auto byte = bytes[position++];

    budget.addWork();

    if (value > (std::numeric_limits<std::uint32_t>::max() >> 7)) {
      throw Error(ErrorCode::INVALID_DATA, "MOBI index variable integer overflow");
    }

    value = (value << 7) | (byte & 0x7f);

    if ((byte & 0x80) != 0) {
      return value;
    }
  }

  throw Error(ErrorCode::INVALID_DATA, "Unterminated MOBI index variable integer");
}

struct Tag {
  std::uint8_t id{}, values{}, mask{}, end{};
};

struct TagTable {
  std::size_t controls{};
  std::vector<Tag> tags;
};

TagTable readTags(Context &context, std::span<const std::uint8_t> record, std::size_t offset) {
  requireMagic(record, offset, "TAGX");

  const auto header = slice(record, offset, TAGX_HEADER_SIZE);
  const auto length = u32(header, 4);

  TagTable result;

  result.controls = u32(header, 8);

  if (length < TAGX_HEADER_SIZE || (length - TAGX_HEADER_SIZE) % 4 != 0) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid TAGX length");
  }

  const auto bytes = slice(record, offset, length);
  const auto count = (length - TAGX_HEADER_SIZE) / 4;
  std::size_t control{};
  unsigned usedMask{};
  std::set<unsigned> ids;

  context.budget.addMetadata(multiplied(count, sizeof(Tag)));
  context.budget.addWork(count);
  result.tags.reserve(count);

  for (std::size_t i = TAGX_HEADER_SIZE; i < bytes.size(); i += 4) {
    const Tag tag{bytes[i], bytes[i + 1], bytes[i + 2], bytes[i + 3]};

    if ((tag.end & 1) != 0) {
      if (++control > result.controls) {
        throw Error(ErrorCode::INVALID_DATA, "TAGX control-byte count is inconsistent");
      }

      usedMask = 0;
    } else {
      if (control >= result.controls || tag.mask == 0 || tag.values == 0 || (usedMask & tag.mask) != 0 ||
          !ids.insert(tag.id).second) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid TAGX tag descriptor");
      }

      const auto shifted = static_cast<unsigned>(tag.mask) >> std::countr_zero(static_cast<unsigned>(tag.mask));

      if ((shifted & (shifted + 1)) != 0) {
        throw Error(ErrorCode::INVALID_DATA, "Noncontiguous TAGX mask");
      }

      usedMask |= tag.mask;
    }

    result.tags.push_back(tag);
  }

  return result;
}

IndexEntry readEntry(Context &context, std::span<const std::uint8_t> bytes, const TagTable &table) {
  const auto nameLength = slice(bytes, 0, 1)[0];
  const auto name = slice(bytes, 1, nameLength);
  const auto controlStart = checkedAdd(1, nameLength);
  const auto controls = slice(bytes, controlStart, table.controls);
  std::size_t position = checkedAdd(controlStart, table.controls);
  std::size_t control{};
  IndexEntry result;

  context.budget.addMetadata(nameLength);
  result.name = decodeText(name, 65001, context.budget);

  // Extended byte counts precede all tag values, rather than each tag's values.
  struct Pending {
    std::uint32_t id{};
    std::size_t count{}, bytes{};
    bool byteCount{};
  };

  std::vector<Pending> pending;

  context.budget.addMetadata(multiplied(table.tags.size(), sizeof(Pending)));
  pending.reserve(table.tags.size());

  for (const auto &tag : table.tags) {
    context.budget.addWork();

    if ((tag.end & 1) != 0) {
      ++control;

      continue;
    }

    const auto value = controls[control] & tag.mask;

    Pending item;

    item.id = tag.id;

    if (value == tag.mask && std::popcount(static_cast<unsigned>(tag.mask)) > 1) {
      item.byteCount = true;
      item.bytes = readVariable(bytes, position, context.budget);
    } else {
      const auto count = value == tag.mask ? 1u : value >> std::countr_zero(static_cast<unsigned>(tag.mask));

      item.count = multiplied(count, tag.values);
    }

    pending.push_back(item);
  }

  for (const auto &item : pending) {
    std::vector<std::uint32_t> values;

    if (item.byteCount) {
      const auto end = checkedAdd(position, item.bytes);

      slice(bytes, position, item.bytes);

      while (position < end) {
        context.budget.addMetadata(sizeof(std::uint32_t));
        values.push_back(readVariable(bytes.first(end), position, context.budget));
      }
    } else {
      if (item.count > bytes.size() - position) {
        throw Error(ErrorCode::INVALID_DATA, "TAGX value count exceeds index entry");
      }

      context.budget.addMetadata(multiplied(item.count, sizeof(std::uint32_t)));
      values.reserve(item.count);

      for (std::size_t i = 0; i < item.count; ++i) {
        values.push_back(readVariable(bytes, position, context.budget));
      }
    }

    if (values.empty()) {
      continue;
    }

    context.budget.addMetadata(sizeof(decltype(result.tags)::value_type));
    result.tags.emplace(item.id, std::move(values));
  }

  return result;
}

void readStrings(Context &context, IndexData &result, std::size_t first, std::uint32_t count, std::uint32_t encoding) {
  if (count > CNCX_RECORD_STRIDE) {
    throw Error(ErrorCode::INVALID_DATA, "Too many CNCX records for 32-bit string offsets");
  }

  for (std::size_t i = 0; i < count; ++i) {
    const auto record = context.record(checkedAdd(first, i));
    std::size_t position{};

    if (record.size() > CNCX_RECORD_STRIDE) {
      throw Error(ErrorCode::INVALID_DATA, "CNCX record exceeds its addressing range");
    }

    while (position < record.size()) {
      // CNCX records may have up to three zero alignment bytes. A zero byte
      // cannot terminate a variable integer, so it is not an empty string.
      const auto remaining = record.size() - position;

      if (position != 0 && remaining <= 3 &&
          std::all_of(record.begin() + static_cast<std::ptrdiff_t>(position), record.end(), [](auto byte) {
            return byte == 0;
          })) {
        context.budget.addWork(remaining);

        break;
      }

      const auto key = static_cast<std::uint32_t>(i * CNCX_RECORD_STRIDE + position);
      const auto length = readVariable(record, position, context.budget);
      const auto bytes = slice(record, position, length);

      context.budget.addEntries();
      context.budget.addMetadata(checkedAdd(length, sizeof(decltype(result.strings)::value_type)));
      result.strings.emplace(key, decodeText(bytes, encoding, context.budget));
      position = checkedAdd(position, length);
    }
  }
}
} // namespace

IndexData readIndex(Context &context, std::size_t recordIndex) {
  const auto record = context.record(recordIndex);

  requireMagic(record, 0, "INDX");
  slice(record, 0, INDEX_HEADER_SIZE);

  const auto headerLength = u32(record, 4);
  const auto recordCount = u32(record, 24);
  const auto stringCount = u32(record, 52);
  const auto encodingField = u32(record, 28);
  const auto encoding = encodingField == NO_RECORD ? 65001u : encodingField;

  if (headerLength < INDEX_HEADER_SIZE) {
    throw Error(ErrorCode::INVALID_DATA, "INDX header is too short");
  }

  // Validate the entire contiguous record range before any count-driven loop.
  context.record(checkedAdd(recordIndex, checkedAdd(recordCount, stringCount)));

  const auto tags = readTags(context, record, headerLength);

  IndexData result;

  readStrings(context, result, checkedAdd(recordIndex, checkedAdd(recordCount, 1)), stringCount, encoding);

  for (std::size_t i = 0; i < recordCount; ++i) {
    const auto data = context.record(checkedAdd(recordIndex, i + 1));

    requireMagic(data, 0, "INDX");
    slice(data, 0, INDEX_HEADER_SIZE);

    const auto length = u32(data, 4);
    const auto offsetsStart = u32(data, 20);
    const auto count = u32(data, 24);

    if (length < INDEX_HEADER_SIZE || length > offsetsStart) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid INDX data header length");
    }

    requireMagic(data, offsetsStart, "IDXT");
    slice(data, checkedAdd(offsetsStart, 4), multiplied(count, 2));
    context.budget.addEntries(count);
    context.budget.addMetadata(multiplied(count, sizeof(IndexEntry)));
    context.budget.addWork(count);

    for (std::size_t j = 0; j < count; ++j) {
      const auto start = u16(data, offsetsStart + 4 + 2 * j);
      const auto end = j + 1 == count ? offsetsStart : u16(data, offsetsStart + 4 + 2 * (j + 1));

      if (start < length || start >= end || end > offsetsStart) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid INDX entry offsets");
      }

      result.entries.push_back(readEntry(context, slice(data, start, end - start), tags));
    }
  }

  return result;
}
} // namespace mobi::detail
