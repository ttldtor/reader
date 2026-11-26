// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "compound_file.hpp"

#include <reader/document.hpp>

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace reader::formats::doc {
namespace {
constexpr std::uint32_t FREE_SECTOR = 0xffffffff;
constexpr std::uint32_t END_OF_CHAIN = 0xfffffffe;
constexpr std::uint32_t FAT_SECTOR = 0xfffffffd;
constexpr std::uint32_t DIFAT_SECTOR = 0xfffffffc;
constexpr std::size_t DIRECTORY_ENTRY_BYTES = 128;
constexpr std::size_t MINI_SECTOR_BYTES = 64;
constexpr std::size_t MINI_STREAM_CUTOFF = 4096;
constexpr std::size_t HEADER_DIFAT_ENTRIES = 109;

[[noreturn]] void invalid(const char *message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, message);
}

[[noreturn]] void limit(const char *message) {
  throw ReaderError(ErrorCode::LIMIT_EXCEEDED, message);
}

std::uint16_t read16(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return static_cast<std::uint16_t>(bytes[offset] | (static_cast<unsigned>(bytes[offset + 1]) << 8));
}

std::uint32_t read32(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(read16(bytes, offset)) |
         (static_cast<std::uint32_t>(read16(bytes, offset + 2)) << 16);
}

std::uint64_t read64(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return static_cast<std::uint64_t>(read32(bytes, offset)) |
         (static_cast<std::uint64_t>(read32(bytes, offset + 4)) << 32);
}

std::size_t sectorCountFor(std::size_t size, std::size_t unit) {
  return size / unit + (size % unit != 0);
}

std::u16string foldedName(std::u16string_view name) {
  std::u16string result(name);

  for (auto &character : result) {
    if (character >= u'A' && character <= u'Z') {
      character = static_cast<char16_t>(character + (u'a' - u'A'));
    }
  }

  return result;
}
} // namespace

struct CompoundFile::Impl {
  struct Stream {
    std::uint32_t start;
    std::uint64_t size;
    std::vector<std::uint32_t> chain;
    bool prepared{};
  };

  std::span<const std::uint8_t> bytes;
  CompoundLimits limits;
  std::size_t sectorBytes{};
  std::size_t sectorCount{};
  std::size_t chainSteps{};
  std::size_t readBytes{};
  bool version3{};
  std::vector<std::uint32_t> fat;
  std::vector<std::uint8_t> claimedSectors;
  std::vector<std::uint32_t> directory;
  std::map<std::u16string, Stream> streams;
  Stream miniStream{};
  std::uint32_t miniFatStart{};
  std::size_t miniFatCount{};
  std::vector<std::uint32_t> miniFat;
  std::vector<std::uint8_t> claimedMiniSectors;

  Impl(std::span<const std::uint8_t> input, CompoundLimits bounds) : bytes(input), limits(bounds) {
    readHeader();
    readFat();
    readDirectory();
    // Claim allocation metadata before any regular stream can overlap it.
    prepareMini();
  }

  void charge(std::size_t steps = 1) {
    if (steps > limits.maxChainSteps - chainSteps) {
      limit("CFB cumulative traversal limit exceeded");
    }

    chainSteps += steps;
  }

  std::span<const std::uint8_t> sectorPayload(std::uint32_t id, std::size_t requiredBytes) const {
    if (id >= sectorCount || requiredBytes > sectorBytes) {
      invalid("CFB sector lies outside the input");
    }

    const auto offset = (static_cast<std::size_t>(id) + 1) * sectorBytes;

    if (requiredBytes > bytes.size() - offset) {
      invalid("CFB sector is missing required payload bytes");
    }

    return bytes.subspan(offset, requiredBytes);
  }

  std::span<const std::uint8_t> sector(std::uint32_t id) const {
    // Allocation and directory metadata always occupy complete physical sectors.
    return sectorPayload(id, sectorBytes);
  }

  void claim(std::uint32_t id) {
    if (id >= sectorCount || claimedSectors[id]) {
      invalid("CFB sector is outside the input, cyclic or shared");
    }

    charge();
    claimedSectors[id] = 1;
  }

  void readHeader() {
    constexpr std::array<std::uint8_t, 8> SIGNATURE{0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};

    if (bytes.size() > limits.maxInputBytes) {
      limit("CFB input byte limit exceeded");
    }

    if (bytes.size() < 512 || !std::equal(SIGNATURE.begin(), SIGNATURE.end(), bytes.begin())) {
      invalid("Invalid or truncated CFB header");
    }

    const auto version = read16(bytes, 26);
    const auto shift = read16(bytes, 30);

    if ((version != 3 && version != 4) || shift != (version == 3 ? 9 : 12) || read16(bytes, 28) != 0xfffe ||
        read16(bytes, 32) != 6 || read32(bytes, 56) != MINI_STREAM_CUTOFF) {
      invalid("Unsupported CFB header geometry");
    }

    version3 = version == 3;
    sectorBytes = std::size_t{1} << shift;

    if (bytes.size() < 3 * sectorBytes) {
      invalid("Truncated CFB sector array");
    }

    if (version3 && read32(bytes, 40) != 0) {
      invalid("CFB v3 directory sector count must be zero");
    }

    // A final data sector may omit unused padding, never declared payload bytes.
    sectorCount = sectorCountFor(bytes.size(), sectorBytes) - 1;

    if (sectorCount >= DIFAT_SECTOR) {
      limit("CFB sector address space exceeded");
    }

    claimedSectors.resize(sectorCount);
    miniFatStart = read32(bytes, 60);
    miniFatCount = read32(bytes, 64);
  }

  void readFat() {
    const auto fatCount = read32(bytes, 44);
    const auto difatCount = read32(bytes, 72);
    const auto entriesPerSector = sectorBytes / 4;
    std::vector<std::uint32_t> fatSectors;
    std::vector<std::uint32_t> difatSectors;

    if (!fatCount || fatCount > sectorCount || difatCount > sectorCount ||
        fatCount < sectorCountFor(sectorCount, entriesPerSector)) {
      invalid("Invalid CFB allocation table size");
    }

    fatSectors.reserve(fatCount);

    const auto appendFat = [&](std::uint32_t id) {
      if (id == FREE_SECTOR) {
        return;
      }

      if (fatSectors.size() >= fatCount) {
        invalid("CFB DIFAT contains excess FAT sectors");
      }

      claim(id);
      fatSectors.push_back(id);
    };

    for (std::size_t i = 0; i < HEADER_DIFAT_ENTRIES; ++i) {
      appendFat(read32(bytes, 76 + 4 * i));
    }

    auto next = read32(bytes, 68);

    for (std::size_t i = 0; i < difatCount; ++i) {
      claim(next);
      difatSectors.push_back(next);

      const auto data = sector(next);

      for (std::size_t j = 0; j + 1 < entriesPerSector; ++j) {
        appendFat(read32(data, 4 * j));
      }

      next = read32(data, sectorBytes - 4);
    }

    if (next != END_OF_CHAIN || fatSectors.size() != fatCount) {
      invalid("Invalid CFB DIFAT termination or FAT count");
    }

    // Never expose FAT padding as addresses: only physical input sectors exist.
    fat.reserve(sectorCount);

    for (const auto id : fatSectors) {
      const auto data = sector(id);

      for (std::size_t j = 0; j < entriesPerSector && fat.size() < sectorCount; ++j) {
        fat.push_back(read32(data, 4 * j));
      }
    }

    for (const auto id : fatSectors) {
      if (fat[id] != FAT_SECTOR) {
        invalid("CFB FAT sector lacks its allocation marker");
      }
    }

    for (const auto id : difatSectors) {
      if (fat[id] != DIFAT_SECTOR) {
        invalid("CFB DIFAT sector lacks its allocation marker");
      }
    }
  }

  std::vector<std::uint32_t> regularChain(std::uint32_t start, std::size_t count, std::size_t lastPayloadBytes = 0) {
    std::vector<std::uint32_t> result;

    if (count > sectorCount) {
      invalid("CFB stream size exceeds physical sector capacity");
    }

    result.reserve(count);

    for (std::size_t i = 0; i < count; ++i) {
      claim(start);
      sectorPayload(start, i + 1 == count && lastPayloadBytes ? lastPayloadBytes : sectorBytes);
      result.push_back(start);
      start = fat[start];
    }

    if (start != END_OF_CHAIN) {
      invalid("CFB stream chain does not match its declared size");
    }

    return result;
  }

  std::span<const std::uint8_t> directoryEntry(std::uint32_t id) const {
    const auto entriesPerSector = sectorBytes / DIRECTORY_ENTRY_BYTES;

    if (id / entriesPerSector >= directory.size()) {
      invalid("CFB directory ID is outside its chain");
    }

    return sector(directory[id / entriesPerSector])
      .subspan((id % entriesPerSector) * DIRECTORY_ENTRY_BYTES, DIRECTORY_ENTRY_BYTES);
  }

  std::u16string entryName(std::span<const std::uint8_t> data) const {
    const auto length = read16(data, 64);

    if (length < 2 || length > 64 || length % 2 != 0 || read16(data, length - 2) != 0) {
      invalid("Invalid CFB directory name length or terminator");
    }

    std::u16string result;

    for (std::size_t i = 0; i + 2 < length; i += 2) {
      const auto character = read16(data, i);

      if (!character) {
        invalid("Embedded null in CFB directory name");
      }

      result.push_back(static_cast<char16_t>(character));
    }

    return result;
  }

  Stream entryStream(std::span<const std::uint8_t> data) const {
    // MS-CFB 2.6.3 requires accepting old v3 files with an uninitialized high DWORD.
    return {read32(data, 116), version3 ? read32(data, 120) : read64(data, 120), {}, false};
  }

  void readDirectory() {
    auto next = read32(bytes, 48);
    const auto entriesPerSector = sectorBytes / DIRECTORY_ENTRY_BYTES;

    while (next != END_OF_CHAIN) {
      if (directory.size() >= limits.maxDirectoryEntries / entriesPerSector) {
        limit("CFB directory entry limit exceeded");
      }

      claim(next);
      sector(next);
      directory.push_back(next);
      next = fat[next];
    }

    if (directory.empty() || (!version3 && directory.size() != read32(bytes, 40))) {
      invalid("Missing or inconsistent CFB directory chain");
    }

    const auto root = directoryEntry(0);

    if (root[66] != 5 || entryName(root) != u"Root Entry" || read32(root, 68) != FREE_SECTOR ||
        read32(root, 72) != FREE_SECTOR) {
      invalid("Invalid CFB root directory entry");
    }

    miniStream = entryStream(root);

    std::vector<std::uint32_t> pending{read32(root, 76)};
    std::vector<bool> visited(directory.size() * entriesPerSector);
    std::set<std::u16string> names;

    // Follow only root siblings, never child trees belonging to embedded OLE storages.
    while (!pending.empty()) {
      const auto id = pending.back();

      pending.pop_back();

      if (id == FREE_SECTOR) {
        continue;
      }

      charge();

      if (id == 0 || id >= visited.size() || visited[id]) {
        invalid("Cyclic, repeated or invalid CFB root directory ID");
      }

      visited[id] = true;

      const auto data = directoryEntry(id);

      if (data[66] != 1 && data[66] != 2) {
        invalid("Invalid CFB root child object type");
      }

      auto name = foldedName(entryName(data));

      if (!names.insert(name).second) {
        invalid("Duplicate CFB root directory name");
      }

      if (data[66] == 2) {
        streams.emplace(std::move(name), entryStream(data));
      }

      pending.push_back(read32(data, 68));
      pending.push_back(read32(data, 72));
    }
  }

  std::size_t checkedSize(const Stream &stream) const {
    if (stream.size > limits.maxStreamBytes) {
      limit("CFB stream byte limit exceeded");
    }

    return static_cast<std::size_t>(stream.size);
  }

  void prepareMini() {
    const auto size = checkedSize(miniStream);

    if (size % MINI_SECTOR_BYTES != 0) {
      invalid("CFB root mini stream has a partial mini sector");
    }

    miniStream.chain = regularChain(miniStream.start, sectorCountFor(size, sectorBytes), size % sectorBytes);

    const auto miniFatChain = regularChain(miniFatStart, miniFatCount);
    const auto count = size / MINI_SECTOR_BYTES;

    if (count > miniFatChain.size() * (sectorBytes / 4)) {
      invalid("CFB mini FAT cannot address the root mini stream");
    }

    miniFat.reserve(count);

    for (const auto id : miniFatChain) {
      const auto data = sector(id);

      for (std::size_t i = 0; i < sectorBytes / 4 && miniFat.size() < count; ++i) {
        miniFat.push_back(read32(data, 4 * i));
      }
    }

    claimedMiniSectors.resize(count);
  }

  void prepareStream(Stream &stream, std::size_t size) {
    if (stream.prepared) {
      return;
    }

    if (size >= MINI_STREAM_CUTOFF || size == 0) {
      stream.chain = regularChain(stream.start, sectorCountFor(size, sectorBytes), size % sectorBytes);
    } else {
      const auto count = sectorCountFor(size, MINI_SECTOR_BYTES);
      auto next = stream.start;
      std::vector<std::uint32_t> chain;

      chain.reserve(count);

      for (std::size_t i = 0; i < count; ++i) {
        charge();

        if (next >= miniFat.size() || claimedMiniSectors[next]) {
          invalid("CFB mini sector is outside its stream, cyclic or shared");
        }

        claimedMiniSectors[next] = 1;
        chain.push_back(next);
        next = miniFat[next];
      }

      if (next != END_OF_CHAIN) {
        invalid("CFB mini chain does not match its declared size");
      }

      stream.chain = std::move(chain);
    }

    stream.prepared = true;
  }

  std::vector<std::uint8_t> readStream(std::u16string_view name) {
    const auto found = streams.find(foldedName(name));

    if (found == streams.end()) {
      invalid("Required root CFB stream is missing");
    }

    auto &stream = found->second;
    const auto size = checkedSize(stream);

    if (size > limits.maxReadBytes - readBytes) {
      limit("CFB cumulative read byte limit exceeded");
    }

    readBytes += size;
    prepareStream(stream, size);
    charge(stream.chain.size());

    std::vector<std::uint8_t> result;

    result.reserve(size);

    for (const auto id : stream.chain) {
      std::span<const std::uint8_t> data;

      if (size < MINI_STREAM_CUTOFF) {
        const auto offset = static_cast<std::size_t>(id) * MINI_SECTOR_BYTES;

        data = sectorPayload(miniStream.chain[offset / sectorBytes], offset % sectorBytes + MINI_SECTOR_BYTES)
                 .subspan(offset % sectorBytes, MINI_SECTOR_BYTES);
      } else {
        data = sectorPayload(id, std::min(size - result.size(), sectorBytes));
      }

      const auto count = std::min(size - result.size(), data.size());

      result.insert(result.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(count));
    }

    return result;
  }
};

CompoundFile::CompoundFile(std::span<const std::uint8_t> bytes, CompoundLimits limits)
    : impl(std::make_unique<Impl>(bytes, limits)) {
}

CompoundFile::~CompoundFile() = default;

bool CompoundFile::hasStream(std::u16string_view name) const {
  return impl->streams.contains(foldedName(name));
}

std::vector<std::uint8_t> CompoundFile::readStream(std::u16string_view name) {
  return impl->readStream(name);
}
} // namespace reader::formats::doc
