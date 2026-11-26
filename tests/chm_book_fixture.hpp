// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
// Internal original fixture helper, reused from this task's original chm_archive_tests.cpp.
// make(entries, content) builds an in-memory ITSF container; invalid fixture sizes throw.
#pragma once
#include "chm/chm_archive.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
using reader::formats::chm::Entry;

namespace bookfixture {
using Bytes = std::vector<std::uint8_t>;
constexpr unsigned CHUNK_BYTES = 1024;
constexpr unsigned NO_CHUNK = 0xffffffffU;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

void put16(Bytes &bytes, std::size_t at, std::uint16_t value) {
  bytes.at(at) = static_cast<std::uint8_t>(value);
  bytes.at(at + 1) = static_cast<std::uint8_t>(value >> 8);
}

void put32(Bytes &bytes, std::size_t at, std::uint32_t value) {
  for (unsigned byte = 0; byte < 4; ++byte) {
    bytes.at(at + byte) = static_cast<std::uint8_t>(value >> (byte * 8));
  }
}

void put64(Bytes &bytes, std::size_t at, std::uint64_t value) {
  for (unsigned byte = 0; byte < 8; ++byte) {
    bytes.at(at + byte) = static_cast<std::uint8_t>(value >> (byte * 8));
  }
}

void tag(Bytes &bytes, std::size_t at, std::string_view value) {
  std::copy(value.begin(), value.end(), bytes.begin() + static_cast<std::ptrdiff_t>(at));
}

void integer(Bytes &bytes, std::uint64_t value) {
  std::array<std::uint8_t, 10> groups{};
  std::size_t count = 0;

  do {
    groups[count++] = static_cast<std::uint8_t>(value & 127);
    value >>= 7;
  } while (value != 0);

  while (count != 0) {
    --count;
    bytes.push_back(static_cast<std::uint8_t>(groups[count] | (count == 0 ? 0 : 128)));
  }
}

struct Fixture {
  Bytes bytes;
  std::size_t info{};
  std::size_t directory{};
  std::size_t leaf{};
  std::size_t data{};
};

Fixture make(std::vector<Entry> entries, Bytes content, unsigned version = 3, bool withIndex = false) {
  Fixture result;
  const auto header = version == 3 ? 96U : 88U;
  const auto chunks = withIndex ? 2U : 1U;
  const auto leafIndex = withIndex ? 1U : 0U;

  result.info = header;
  result.directory = header + 24;
  result.leaf = result.directory + 84 + leafIndex * CHUNK_BYTES;
  result.data = result.directory + 84 + chunks * CHUNK_BYTES;
  result.bytes.resize(result.data);
  result.bytes.insert(result.bytes.end(), content.begin(), content.end());

  auto &bytes = result.bytes;

  tag(bytes, 0, "ITSF");
  put32(bytes, 4, version);
  put32(bytes, 8, header);
  put32(bytes, 12, 1);
  put32(bytes, 20, 0x409);

  const std::array<std::uint8_t, 16> guid1{0x10, 0xfd, 0x01, 0x7c, 0xaa, 0x7b, 0xd0, 0x11,
                                           0x9e, 0x0c, 0x00, 0xa0, 0xc9, 0x22, 0xe6, 0xec};
  auto guid2 = guid1;
  const std::array<std::uint8_t, 16> directoryGuid{0x6a, 0x92, 0x02, 0x5d, 0x2e, 0x21, 0xd0, 0x11,
                                                   0x9d, 0xf9, 0x00, 0xa0, 0xc9, 0x22, 0xe6, 0xec};

  guid2[0] = 0x11;
  std::copy(guid1.begin(), guid1.end(), bytes.begin() + 24);
  std::copy(guid2.begin(), guid2.end(), bytes.begin() + 40);
  put64(bytes, 56, result.info);
  put64(bytes, 64, 24);
  put64(bytes, 72, result.directory);
  put64(bytes, 80, 84 + chunks * CHUNK_BYTES);

  if (version == 3) {
    put64(bytes, 88, result.data);
  }

  put32(bytes, result.info, 0x1fe);
  put64(bytes, result.info + 8, bytes.size());
  tag(bytes, result.directory, "ITSP");
  put32(bytes, result.directory + 4, 1);
  put32(bytes, result.directory + 8, 84);
  put32(bytes, result.directory + 12, 10);
  put32(bytes, result.directory + 16, CHUNK_BYTES);
  put32(bytes, result.directory + 20, 2);
  put32(bytes, result.directory + 24, withIndex ? 2 : 1);
  put32(bytes, result.directory + 28, withIndex ? 0 : NO_CHUNK);
  put32(bytes, result.directory + 32, leafIndex);
  put32(bytes, result.directory + 36, leafIndex);
  put32(bytes, result.directory + 40, NO_CHUNK);
  put32(bytes, result.directory + 44, chunks);
  put32(bytes, result.directory + 48, 0x409);
  std::copy(directoryGuid.begin(), directoryGuid.end(), bytes.begin() + result.directory + 52);
  put32(bytes, result.directory + 68, 84);

  if (withIndex) {
    tag(bytes, result.directory + 84, "PMGI");
    put32(bytes, result.directory + 88, CHUNK_BYTES - 8);
  }

  tag(bytes, result.leaf, "PMGL");
  put32(bytes, result.leaf + 12, NO_CHUNK);
  put32(bytes, result.leaf + 16, NO_CHUNK);

  Bytes records;
  std::vector<std::size_t> starts;

  for (const auto &entry : entries) {
    starts.push_back(records.size());
    integer(records, entry.name.size());
    records.insert(records.end(), entry.name.begin(), entry.name.end());
    integer(records, entry.section);
    integer(records, entry.offset);
    integer(records, entry.length);
  }

  const auto quickrefs = entries.empty() ? 0 : (entries.size() - 1) / 5;

  check(20 + records.size() + 2 + quickrefs * 2 <= CHUNK_BYTES, "synthetic PMGL does not fit");
  put32(bytes, result.leaf + 4, static_cast<std::uint32_t>(CHUNK_BYTES - 20 - records.size()));
  std::copy(records.begin(), records.end(), bytes.begin() + result.leaf + 20);

  const auto putTail16 = [&](std::size_t reverse, std::size_t value) {
    bytes.at(result.leaf + CHUNK_BYTES - reverse) = static_cast<std::uint8_t>(value);
    bytes.at(result.leaf + CHUNK_BYTES - reverse + 1) = static_cast<std::uint8_t>(value >> 8);
  };

  putTail16(2, entries.size());

  for (std::size_t quickref = 1; quickref <= quickrefs; ++quickref) {
    putTail16(2 * (quickref + 1), starts[quickref * 5]);
  }

  return result;
}

} // namespace bookfixture
