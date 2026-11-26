// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// Container layout and storage behavior adapted from CHMate, copyright (c) 2026 Roman Chojnacki.
// Reference: Alpaq92/CHMate commit 03cd69876e2efafc929a699fba3065c406df2786, itsf.js/content.js.
// Retain the accompanying upstream MIT notice with distributions.

#include "chm_archive.hpp"

#include "lzx.hpp"
#include "reader/document.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <utility>

namespace reader::formats::chm {
namespace {
using Bytes = std::span<const std::uint8_t>;
constexpr std::uint64_t FRAME_BYTES = 32768;
constexpr std::uint64_t MAX_WINDOW_BYTES = 2 * 1024 * 1024;
constexpr std::uint32_t NO_CHUNK = 0xffffffffU;
constexpr std::size_t NOT_FOUND = std::numeric_limits<std::size_t>::max();
constexpr std::string_view CONTROL_PATH = "::DataSpace/Storage/MSCompressed/ControlData";
constexpr std::string_view CONTENT_PATH = "::DataSpace/Storage/MSCompressed/Content";
constexpr std::string_view RESET_PATH =
  "::DataSpace/Storage/MSCompressed/Transform/{7FC28940-9D31-11D0-9B27-00A0C91E9C7C}/InstanceData/ResetTable";
constexpr std::array<std::uint8_t, 16> ITSF_GUID_1{0x10, 0xfd, 0x01, 0x7c, 0xaa, 0x7b, 0xd0, 0x11,
                                                   0x9e, 0x0c, 0x00, 0xa0, 0xc9, 0x22, 0xe6, 0xec};
constexpr std::array<std::uint8_t, 16> ITSF_GUID_2{0x11, 0xfd, 0x01, 0x7c, 0xaa, 0x7b, 0xd0, 0x11,
                                                   0x9e, 0x0c, 0x00, 0xa0, 0xc9, 0x22, 0xe6, 0xec};
constexpr std::array<std::uint8_t, 16> ITSP_GUID{0x6a, 0x92, 0x02, 0x5d, 0x2e, 0x21, 0xd0, 0x11,
                                                 0x9d, 0xf9, 0x00, 0xa0, 0xc9, 0x22, 0xe6, 0xec};

[[noreturn]] void fail(const char *message, ErrorCode code = ErrorCode::INVALID_DOCUMENT) {
  throw ReaderError(code, std::string("CHM: ") + message);
}

class WorkBudget {
public:
  explicit WorkBudget(std::uint64_t &remaining) : remaining_(remaining) {
  }

  void spend(std::uint64_t amount = 1) {
    if (amount > remaining_) {
      fail("parser work limit exceeded", ErrorCode::LIMIT_EXCEEDED);
    }

    remaining_ -= amount;
  }

private:
  std::uint64_t &remaining_;
};

Bytes range(Bytes input, std::uint64_t offset, std::uint64_t length) {
  if (offset > input.size() || length > input.size() - offset) {
    fail("range extends beyond its enclosing storage");
  }

  return input.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
}

std::uint32_t u32(Bytes input, std::uint64_t offset) {
  const auto bytes = range(input, offset, 4);

  return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
         (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
}

std::uint64_t u64(Bytes input, std::uint64_t offset) {
  const auto low = u32(input, offset);
  const auto high = u32(input, offset + 4);

  return static_cast<std::uint64_t>(low) | (static_cast<std::uint64_t>(high) << 32);
}

unsigned u16(Bytes input, std::size_t offset) {
  const auto bytes = range(input, offset, 2);

  return bytes[0] | (static_cast<unsigned>(bytes[1]) << 8);
}

bool signature(Bytes input, std::size_t offset, std::string_view expected) {
  const auto bytes = range(input, offset, expected.size());

  return std::equal(bytes.begin(), bytes.end(), expected.begin(), expected.end());
}

void checkGuid(Bytes input, std::size_t offset, const std::array<std::uint8_t, 16> &expected) {
  const auto actual = range(input, offset, expected.size());

  if (!std::equal(actual.begin(), actual.end(), expected.begin(), expected.end())) {
    fail("unsupported container GUID", ErrorCode::UNSUPPORTED_FORMAT);
  }
}

std::uint64_t encodedInteger(Bytes input, std::size_t &position, WorkBudget &work) {
  std::uint64_t value = 0;

  for (unsigned group = 0; group < 10; ++group) {
    work.spend();

    if (position == input.size() || value > (std::numeric_limits<std::uint64_t>::max() >> 7)) {
      fail("truncated or overflowing encoded integer");
    }

    const auto byte = input[position++];

    value = (value << 7) | (byte & 0x7fU);

    if ((byte & 0x80U) == 0) {
      return value;
    }
  }

  fail("encoded integer exceeds 64 bits");
}

bool separator(char value) {
  return value == '/' || value == '\\';
}

void validateName(std::string_view name, WorkBudget &work) {
  if (name.empty()) {
    fail("empty directory or lookup name");
  }

  work.spend(name.size());

  for (std::size_t position = 0; position < name.size();) {
    const auto first = static_cast<unsigned char>(name[position++]);

    if (first < 0x80) {
      if (first < 0x20 || first == 0x7f) {
        fail("control character in an internal name");
      }

      continue;
    }

    unsigned continuation = 0;
    std::uint32_t scalar = 0;
    std::uint32_t minimum = 0;

    if (first >= 0xc2 && first <= 0xdf) {
      continuation = 1;
      scalar = first & 0x1fU;
      minimum = 0x80;
    } else if (first >= 0xe0 && first <= 0xef) {
      continuation = 2;
      scalar = first & 0x0fU;
      minimum = 0x800;
    } else if (first >= 0xf0 && first <= 0xf4) {
      continuation = 3;
      scalar = first & 7U;
      minimum = 0x10000;
    } else {
      fail("invalid UTF-8 in an internal name");
    }

    if (continuation > name.size() - position) {
      fail("truncated UTF-8 in an internal name");
    }

    for (unsigned byte = 0; byte < continuation; ++byte) {
      const auto next = static_cast<unsigned char>(name[position++]);

      if ((next & 0xc0U) != 0x80U) {
        fail("invalid UTF-8 continuation in an internal name");
      }

      scalar = (scalar << 6) | (next & 0x3fU);
    }

    if (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) {
      fail("invalid UTF-8 scalar in an internal name");
    }
  }

  for (std::size_t begin = 0; begin < name.size();) {
    while (begin < name.size() && separator(name[begin])) {
      ++begin;
    }

    auto end = begin;

    while (end < name.size() && !separator(name[end])) {
      ++end;
    }

    if (name.substr(begin, end - begin) == "..") {
      fail("parent traversal in an internal name");
    }

    begin = end;
  }
}

std::string normalizedName(std::string_view name, WorkBudget &work) {
  validateName(name, work);

  std::string result;

  work.spend(name.size() + 1);
  result.reserve(name.size() + 1);

  for (std::size_t begin = 0; begin < name.size();) {
    while (begin < name.size() && separator(name[begin])) {
      ++begin;
    }

    auto end = begin;

    while (end < name.size() && !separator(name[end])) {
      ++end;
    }

    const auto part = name.substr(begin, end - begin);

    if (!part.empty() && part != ".") {
      if (!result.empty() || !part.starts_with("::")) {
        result.push_back('/');
      }

      result.append(part);
    }

    begin = end;
  }

  if (result.empty()) {
    result = "/";
  }

  return result;
}

void foldAscii(std::string &name) {
  for (auto &byte : name) {
    if (byte >= 'A' && byte <= 'Z') {
      byte = static_cast<char>(byte + ('a' - 'A'));
    }
  }
}

struct Directory {
  Bytes bytes;
  std::size_t headerBytes{};
  std::size_t chunkBytes{};
  std::uint32_t chunks{};
  std::uint32_t first{};
  std::uint32_t last{};
  std::uint64_t quickrefInterval{};

  Bytes chunk(std::uint32_t index) const {
    if (index >= chunks) {
      fail("directory link points beyond the chunk table");
    }

    return range(bytes, headerBytes + static_cast<std::uint64_t>(index) * chunkBytes, chunkBytes);
  }

  std::size_t entriesEnd(Bytes block, std::size_t header) const {
    const auto free = u32(block, 4);

    if (free < 2 || free > block.size() || block.size() - free < header) {
      fail("invalid directory quickref/free region");
    }

    return block.size() - free;
  }

  void validateLinks(WorkBudget &work) const {
    std::uint32_t leafCount = 0;

    for (std::uint32_t index = 0; index < chunks; ++index) {
      work.spend();

      const auto block = chunk(index);

      if (signature(block, 0, "PMGI")) {
        entriesEnd(block, 8);

        continue;
      }

      if (!signature(block, 0, "PMGL")) {
        fail("unknown directory chunk signature");
      }

      entriesEnd(block, 20);
      ++leafCount;
    }

    if (leafCount == 0) {
      fail("directory contains no PMGL listing chunk");
    }

    auto current = first;
    auto previous = NO_CHUNK;
    std::uint32_t visited = 0;

    while (current != NO_CHUNK) {
      work.spend();

      if (++visited > leafCount) {
        fail("cycle in PMGL listing links");
      }

      const auto block = chunk(current);

      if (!signature(block, 0, "PMGL") || u32(block, 12) != previous) {
        fail("inconsistent PMGL listing links");
      }

      previous = current;
      current = u32(block, 16);
    }

    if (visited != leafCount || previous != last) {
      fail("PMGL listing chain does not cover the directory");
    }
  }
};

template <typename Visitor> void visitEntries(const Directory &directory, WorkBudget &work, Visitor visitor) {
  for (std::uint32_t chunk = 0; chunk < directory.chunks; ++chunk) {
    const auto block = directory.chunk(chunk);

    if (!signature(block, 0, "PMGL")) {
      continue;
    }

    const auto end = directory.entriesEnd(block, 20);
    const auto declared = u16(block, block.size() - 2);
    const auto quickrefs = declared == 0 ? 0 : (declared - 1) / directory.quickrefInterval;

    if (2 + quickrefs * 2 > block.size() - end) {
      fail("quickref table overlaps directory entries");
    }

    const auto records = block.first(end);
    std::size_t position = 20;
    unsigned count = 0;

    while (position < end) {
      work.spend();

      if (count >= declared) {
        fail("PMGL entry count is smaller than its records");
      }

      if (count != 0 && count % directory.quickrefInterval == 0) {
        const auto quickref = count / directory.quickrefInterval;
        const auto offset = u16(block, block.size() - 2 * (quickref + 1));

        if (offset != position - 20) {
          fail("quickref does not identify an entry boundary");
        }
      }

      const auto nameBytes = encodedInteger(records, position, work);
      const auto rawName = range(records, position, nameBytes);
      const std::string_view name(reinterpret_cast<const char *>(rawName.data()), rawName.size());

      position += rawName.size();

      const auto section = encodedInteger(records, position, work);
      const auto offset = encodedInteger(records, position, work);
      const auto length = encodedInteger(records, position, work);

      if (section > std::numeric_limits<std::uint32_t>::max() ||
          length > std::numeric_limits<std::uint64_t>::max() - offset) {
        fail("directory storage section or extent overflows");
      }

      visitor(name, static_cast<std::uint32_t>(section), offset, length);
      ++count;
    }

    if (count != declared) {
      fail("PMGL entry count is larger than its records");
    }
  }
}
} // namespace

ChmArchive::ChmArchive(std::span<const std::uint8_t> input, ArchiveLimits limits)
    : input_(input), limits_(limits), metadataWorkRemaining_(limits.maxWorkUnits) {
  if (input_.size() > limits_.maxInputBytes) {
    fail("file exceeds the configured input limit", ErrorCode::LIMIT_EXCEEDED);
  }

  WorkBudget work(metadataWorkRemaining_);

  work.spend();

  if (!signature(input_, 0, "ITSF")) {
    fail("missing ITSF signature");
  }

  const auto version = u32(input_, 4);

  if (version != 2 && version != 3) {
    fail("unsupported ITSF version", ErrorCode::UNSUPPORTED_FORMAT);
  }

  const auto headerBytes = u32(input_, 8);
  const auto minimumHeader = version == 3 ? 96U : 88U;

  if (headerBytes < minimumHeader) {
    fail("truncated ITSF header length");
  }

  range(input_, 0, headerBytes);
  languageId_ = u32(input_, 20);
  checkGuid(input_, 24, ITSF_GUID_1);
  checkGuid(input_, 40, ITSF_GUID_2);

  const auto info = range(input_, u64(input_, 56), u64(input_, 64));
  const auto directoryOffset = u64(input_, 72);
  const auto directoryLength = u64(input_, 80);
  if (info.size() < 24 || u32(info, 0) != 0x1fe) {
    fail("invalid ITSF file-information section");
  }

  const auto declaredSize = u64(info, 8);

  if (declaredSize != input_.size()) {
    fail("declared file size disagrees with the input");
  }

  if (directoryLength > limits_.maxIndexBytes) {
    fail("directory exceeds the configured index limit", ErrorCode::LIMIT_EXCEEDED);
  }

  const auto directoryBytes = range(input_, directoryOffset, directoryLength);

  contentOffset_ = version == 3 ? u64(input_, 88) : directoryOffset + directoryLength;
  range(input_, contentOffset_, 0);

  if (!signature(directoryBytes, 0, "ITSP") || u32(directoryBytes, 4) != 1) {
    fail("unsupported ITSP directory header", ErrorCode::UNSUPPORTED_FORMAT);
  }

  checkGuid(directoryBytes, 52, ITSP_GUID);

  Directory directory;

  directory.bytes = directoryBytes;
  directory.headerBytes = u32(directoryBytes, 8);
  directory.chunkBytes = u32(directoryBytes, 16);
  directory.chunks = u32(directoryBytes, 44);
  directory.first = u32(directoryBytes, 32);
  directory.last = u32(directoryBytes, 36);

  const auto density = u32(directoryBytes, 20);
  const auto root = u32(directoryBytes, 28);

  if (directory.headerBytes < 84 || directory.chunkBytes < 22 || directory.chunks == 0 || density > 30 ||
      (root != NO_CHUNK && root >= directory.chunks)) {
    fail("invalid ITSP directory geometry");
  }

  directory.quickrefInterval = 1ULL + (1ULL << density);
  range(directoryBytes, 0, directory.headerBytes);
  range(directoryBytes, directory.headerBytes, static_cast<std::uint64_t>(directory.chunks) * directory.chunkBytes);
  directory.validateLinks(work);

  std::size_t count = 0;
  std::uint64_t indexBytes = 0;

  // Preflight every record before reserving either vector. Their capacities stay fixed thereafter.
  visitEntries(directory, work,
               [&](std::string_view name, std::uint32_t section, std::uint64_t offset, std::uint64_t length) {
                 validateName(name, work);

                 if (count >= limits_.maxEntries) {
                   fail("directory entry count exceeds the configured limit", ErrorCode::LIMIT_EXCEEDED);
                 }

                 const auto recordBytes = sizeof(Entry) + sizeof(Lookup) + 2ULL * (name.size() + 1);

                 if (recordBytes > limits_.maxIndexBytes - indexBytes) {
                   fail("retained directory index exceeds the configured limit", ErrorCode::LIMIT_EXCEEDED);
                 }

                 indexBytes += recordBytes;
                 ++count;

                 if (section == 0) {
                   range(input_, contentOffset_, offset);
                   range(input_, contentOffset_ + offset, length);
                 }
               });

  work.spend(count);
  entries_.reserve(count);
  lookup_.reserve(count);
  visitEntries(directory, work,
               [&](std::string_view name, std::uint32_t section, std::uint64_t offset, std::uint64_t length) {
                 auto normalized = normalizedName(name, work);

                 work.spend(normalized.size());

                 auto key = normalized;

                 work.spend(key.size());
                 foldAscii(key);
                 lookup_.push_back({std::move(key), entries_.size()});
                 entries_.push_back({std::move(normalized), section, offset, length});
               });

  std::sort(lookup_.begin(), lookup_.end(), [&](const Lookup &left, const Lookup &right) {
    work.spend(std::min(left.key.size(), right.key.size()) + 1);

    return left.key < right.key;
  });

  for (std::size_t index = 1; index < lookup_.size(); ++index) {
    work.spend(std::min(lookup_[index - 1].key.size(), lookup_[index].key.size()) + 1);

    if (lookup_[index - 1].key == lookup_[index].key) {
      fail("ambiguous duplicate normalized directory name");
    }
  }
}

std::span<const Entry> ChmArchive::entries() const noexcept {
  return entries_;
}

std::size_t ChmArchive::findEntry(std::string_view name) const {
  WorkBudget work(metadataWorkRemaining_);

  work.spend();

  if (name.size() > limits_.maxIndexBytes) {
    fail("lookup name exceeds the configured index limit", ErrorCode::LIMIT_EXCEEDED);
  }

  auto key = normalizedName(name, work);

  work.spend(key.size());
  foldAscii(key);

  const auto found = std::lower_bound(lookup_.begin(), lookup_.end(), key, [&](const Lookup &entry, const auto &value) {
    work.spend(std::min(entry.key.size(), value.size()) + 1);

    return entry.key < value;
  });

  if (found != lookup_.end()) {
    work.spend(std::min(found->key.size(), key.size()) + 1);
  }

  if (found == lookup_.end() || found->key != key) {
    return NOT_FOUND;
  }

  return found->index;
}

bool ChmArchive::contains(std::string_view name) const {
  return findEntry(name) != NOT_FOUND;
}

std::span<const std::uint8_t> ChmArchive::readPlain(const Entry &entry) const {
  if (entry.section != 0) {
    fail("compressed-storage metadata must be in section zero");
  }

  range(input_, contentOffset_, entry.offset);

  return range(input_, contentOffset_ + entry.offset, entry.length);
}

void ChmArchive::loadCompressed() {
  if (cacheReady_) {
    return;
  }

  WorkBudget work(metadataWorkRemaining_);
  const auto required = [&](std::string_view name) -> const Entry & {
    const auto index = findEntry(name);

    if (index == NOT_FOUND) {
      fail("missing or unsupported MSCompressed storage metadata", ErrorCode::UNSUPPORTED_FORMAT);
    }

    return entries_[index];
  };
  const auto control = readPlain(required(CONTROL_PATH));

  if (!signature(control, 4, "LZXC")) {
    fail("unsupported MSCompressed compression", ErrorCode::UNSUPPORTED_FORMAT);
  }

  const auto controlWords = u32(control, 0);

  if (controlWords < 5 || controlWords > (control.size() - 4) / 4) {
    fail("invalid LZXC control-data length");
  }

  const auto version = u32(control, 8);
  std::uint64_t interval = u32(control, 12);
  std::uint64_t window = u32(control, 16);

  if (version == 1) {
    if (interval % FRAME_BYTES != 0) {
      fail("version-one reset interval is not frame aligned");
    }

    interval /= FRAME_BYTES;
  } else if (version == 2) {
    window *= FRAME_BYTES;
  } else {
    fail("unsupported LZXC control-data version", ErrorCode::UNSUPPORTED_FORMAT);
  }

  if (interval == 0 || window < FRAME_BYTES || window > MAX_WINDOW_BYTES || !std::has_single_bit(window)) {
    fail("invalid LZXC window or reset interval");
  }

  const auto table = readPlain(required(RESET_PATH));

  if (u32(table, 0) != 2 || u32(table, 8) != 8) {
    fail("unsupported LZX reset-table version or record size", ErrorCode::UNSUPPORTED_FORMAT);
  }

  const auto count = u32(table, 4);
  const auto headerBytes = u32(table, 12);
  const auto outputBytes = u64(table, 16);
  const auto compressedBytes = u64(table, 24);
  const auto frameBytes = u64(table, 32);

  if (headerBytes < 40) {
    fail("invalid reset-table header length");
  }

  range(table, headerBytes, static_cast<std::uint64_t>(count) * 8);

  if (frameBytes != FRAME_BYTES) {
    fail("unsupported LZX frame size", ErrorCode::UNSUPPORTED_FORMAT);
  }

  if (outputBytes > limits_.maxExpandedBytes) {
    fail("expanded section exceeds the configured limit", ErrorCode::LIMIT_EXCEEDED);
  }

  const auto frames = outputBytes / FRAME_BYTES + (outputBytes % FRAME_BYTES != 0);

  if (count != frames && (count != frames + 1 || u64(table, headerBytes + frames * 8) != compressedBytes)) {
    fail("reset-table count or terminal sentinel disagrees with the section");
  }

  if (frames > limits_.maxIndexBytes / sizeof(std::uint64_t) ||
      frames > std::numeric_limits<std::size_t>::max() / sizeof(std::uint64_t)) {
    fail("reset-table offsets exceed the configured index limit", ErrorCode::LIMIT_EXCEEDED);
  }

  work.spend(frames + entries_.size());

  std::vector<std::uint64_t> offsets;

  offsets.reserve(static_cast<std::size_t>(frames));

  for (std::uint64_t frame = 0; frame < frames; ++frame) {
    offsets.push_back(u64(table, headerBytes + frame * 8));
  }

  for (const auto &entry : entries_) {
    if (entry.section == 1 && (entry.offset > outputBytes || entry.length > outputBytes - entry.offset)) {
      fail("resource extends beyond the expanded section");
    }
  }

  const auto content = readPlain(required(CONTENT_PATH));
  const auto compressed = range(content, 0, compressedBytes);
  const LzxResetTable metadata{offsets, outputBytes, static_cast<std::uint32_t>(interval),
                               static_cast<std::uint32_t>(window)};
  const LzxLimits decoderLimits{limits_.maxInputBytes, limits_.maxExpandedBytes, MAX_WINDOW_BYTES,
                                limits_.maxWorkUnits};
  auto decoded = decodeLzx(std::as_bytes(compressed), metadata, decoderLimits);

  cache_ = std::move(decoded);
  cacheReady_ = true;
}

std::span<const std::uint8_t> ChmArchive::read(std::string_view name) {
  const auto index = findEntry(name);

  if (index == NOT_FOUND) {
    fail("internal resource was not found");
  }

  const auto &entry = entries_[index];

  if (entry.section == 0) {
    return readPlain(entry);
  }

  if (entry.section != 1) {
    fail("unsupported referenced storage section", ErrorCode::UNSUPPORTED_FORMAT);
  }

  loadCompressed();

  const Bytes bytes(reinterpret_cast<const std::uint8_t *>(cache_.data()), cache_.size());

  return range(bytes, entry.offset, entry.length);
}

std::uint32_t ChmArchive::languageId() const noexcept {
  return languageId_;
}
} // namespace reader::formats::chm