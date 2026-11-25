// Copyright (c) 2026 ttldtor.
// Copyright (c) 2022 John Factotum.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// Adapted portions: see ../NOTICE.md and ../licenses/foliate-js-LICENSE.txt.

#pragma once

#include <array>
#include <limits>
#include <map>
#include <mobi/book.hpp>
#include <string_view>

namespace mobi::detail {
using Bytes = std::vector<std::uint8_t>;
inline constexpr std::uint32_t NO_RECORD = std::numeric_limits<std::uint32_t>::max();

inline bool rawTextElement(std::string_view name) {
  constexpr std::array<std::string_view, 9> NAMES{"script", "style",   "textarea", "title",    "xmp",
                                                  "iframe", "noembed", "noframes", "plaintext"};

  for (const auto candidate : NAMES) {
    if (candidate.size() != name.size()) {
      continue;
    }

    bool matches = true;

    for (std::size_t index = 0; index < name.size(); ++index) {
      const auto byte = name[index];
      const auto folded = byte >= 'A' && byte <= 'Z' ? byte + ('a' - 'A') : byte;

      matches = matches && folded == candidate[index];
    }

    if (matches) {
      return true;
    }
  }

  return false;
}

inline std::size_t checkedAdd(std::size_t left, std::size_t right) {
  if (right > std::numeric_limits<std::size_t>::max() - left) {
    throw Error(ErrorCode::INVALID_DATA, "Integer overflow in MOBI range");
  }

  return left + right;
}

inline std::span<const std::uint8_t> slice(std::span<const std::uint8_t> bytes, std::size_t offset,
                                           std::size_t length) {
  if (offset > bytes.size() || length > bytes.size() - offset) {
    throw Error(ErrorCode::INVALID_DATA, "MOBI range exceeds its record");
  }

  return bytes.subspan(offset, length);
}

inline std::uint16_t u16(std::span<const std::uint8_t> bytes, std::size_t offset) {
  const auto value = slice(bytes, offset, 2);

  return static_cast<std::uint16_t>((static_cast<unsigned>(value[0]) << 8) | value[1]);
}

inline std::uint32_t u32(std::span<const std::uint8_t> bytes, std::size_t offset) {
  const auto value = slice(bytes, offset, 4);

  return (static_cast<std::uint32_t>(value[0]) << 24) | (static_cast<std::uint32_t>(value[1]) << 16) |
         (static_cast<std::uint32_t>(value[2]) << 8) | value[3];
}

struct Budget {
  Limits limits;
  std::size_t expanded{};
  std::size_t metadata{};
  std::size_t work{};
  std::size_t indexEntries{};

  static void charge(std::size_t &used, std::size_t amount, std::size_t limit, std::string_view message) {
    if (used > limit || amount > limit - used) {
      throw Error(ErrorCode::LIMIT_EXCEEDED, std::string(message));
    }

    used += amount;
  }

  void addExpanded(std::size_t amount) {
    charge(expanded, amount, limits.maxExpandedBytes, "MOBI expanded content limit exceeded");
  }

  void addMetadata(std::size_t amount) {
    charge(metadata, amount, limits.maxMetadataBytes, "MOBI metadata limit exceeded");
  }

  void addWork(std::size_t amount = 1) {
    charge(work, amount, limits.maxWorkUnits, "MOBI parser work limit exceeded");
  }

  void addEntries(std::size_t amount = 1) {
    charge(indexEntries, amount, limits.maxIndexEntries, "MOBI index entry limit exceeded");
  }
};

struct RecordRange {
  std::size_t offset{}, length{};
};

// A parse-call-local context; borrowed input spans never escape into a public Book.
struct Context {
  std::span<const std::uint8_t> input;
  std::vector<RecordRange> records;
  std::size_t baseRecord{};
  std::span<const std::uint8_t> header;
  std::uint32_t version{};
  std::uint32_t encoding{65001};
  std::uint32_t resourceStart{NO_RECORD};
  std::size_t textRecords{};
  std::map<std::uint32_t, std::vector<Bytes>> exth;
  Bytes text;
  Budget budget;

  Context(std::span<const std::uint8_t> bytes, Limits limits) : input(bytes), budget{limits} {
  }

  std::span<const std::uint8_t> absoluteRecord(std::size_t index) const {
    if (index >= records.size()) {
      throw Error(ErrorCode::INVALID_DATA, "MOBI record index out of bounds");
    }

    const auto &range = records[index];

    return slice(input, range.offset, range.length);
  }

  std::span<const std::uint8_t> record(std::size_t index) const {
    return absoluteRecord(checkedAdd(baseRecord, index));
  }

  std::uint32_t field(std::size_t offset, std::uint32_t fallback = NO_RECORD) const {
    if (offset > header.size() || header.size() - offset < 4) {
      return fallback;
    }

    return u32(header, offset);
  }
};

struct RawAnchor {
  std::size_t offset{};
  std::string id;
};

struct RawSection {
  std::string id;
  Bytes bytes;
  std::vector<RawAnchor> anchors;
};

struct LinkRewrite {
  std::string from, to;
};

struct Draft {
  std::vector<RawSection> sections;
  std::vector<LinkRewrite> links;
  std::vector<NavigationEntry> navigation;
};

struct IndexEntry {
  std::string name;
  std::map<std::uint32_t, std::vector<std::uint32_t>> tags;
};

struct IndexData {
  std::vector<IndexEntry> entries;
  std::map<std::uint32_t, std::string> strings;
};

inline std::string sectionId(std::size_t index) {
  return "sections/" + std::to_string(checkedAdd(index, 1)) + ".xhtml";
}

std::string decodeText(std::span<const std::uint8_t> bytes, std::uint32_t encoding, Budget &budget);
void loadText(Context &context);
Draft readLegacy(Context &context);
Book finalize(Context &context, Draft draft, Book book);

IndexData readIndex(Context &context, std::size_t recordIndex);
Draft readKf8(Context &context);
} // namespace mobi::detail
