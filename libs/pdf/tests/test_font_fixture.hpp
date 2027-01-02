// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <vector>

namespace reader_pdf::test {
using Data = std::vector<std::uint8_t>;

inline void put16(Data &bytes, std::size_t offset, unsigned value) {
  bytes.at(offset) = std::uint8_t(value >> 8);
  bytes.at(offset + 1) = std::uint8_t(value);
}

inline void put32(Data &bytes, std::size_t offset, std::uint32_t value) {
  put16(bytes, offset, value >> 16);
  put16(bytes, offset + 2, value & 0xffff);
}

inline void word(Data &bytes, unsigned value) {
  const auto offset = bytes.size();
  bytes.resize(offset + 2);
  put16(bytes, offset, value);
}

// Original, minimal sfnt fixture: an arch, its translated half-scale composite,
// and an all-off-curve contour. No external font data is used. It is intentionally
// unhinted, and contains only the tables required by the read-only font decoder.
// A=gid1 (advance .7em); B/e-acute=gid2 (advance .8em, lsb .1em).
// fullUnicode adds U+1F600=gid3. Identity IDs 1..3 work independently of cmap.
inline Data makeTrueTypeFixture(bool fullUnicode = false) {
  Data head(54), hhea(36), maxp(32), hmtx(16), loca(20), glyf, cmap;
  put32(head, 0, 0x10000);
  put32(head, 12, 0x5f0f3cf5);
  put16(head, 18, 1000);
  put16(head, 50, 1);
  put32(hhea, 0, 0x10000);
  put16(hhea, 34, 4);
  put32(maxp, 0, 0x10000);
  put16(maxp, 4, 4);
  put16(maxp, 6, 3);
  put16(maxp, 8, 1);
  put16(maxp, 10, 3);
  put16(maxp, 12, 1);
  put16(maxp, 14, 1);
  put16(maxp, 28, 1);
  put16(maxp, 30, 1);
  put16(head, 40, 1000);
  put16(head, 42, 1000);
  put16(head, 46, 8);
  put16(hhea, 4, 1000);
  put16(hhea, 10, 900);

  for (unsigned index = 0; index < 4; ++index) {
    put16(hmtx, index * 4, 600 + index * 100);
  }

  put16(hmtx, 10, 100);

  put32(loca, 0, 0);
  put32(loca, 4, 0);
  glyf.resize(10);
  put16(glyf, 0, 1);
  put16(glyf, 6, 1000);
  put16(glyf, 8, 1000);
  word(glyf, 2);
  word(glyf, 0);
  glyf.insert(glyf.end(), {1, 0, 1});
  word(glyf, 0);
  word(glyf, 500);
  word(glyf, 500);
  word(glyf, 0);
  word(glyf, 1000);
  word(glyf, unsigned(-1000));
  put32(loca, 8, std::uint32_t(glyf.size()));
  const auto composite = glyf.size();
  glyf.resize(composite + 10);
  put16(glyf, composite, 0xffff);
  put16(glyf, composite + 2, 100);
  put16(glyf, composite + 4, 50);
  put16(glyf, composite + 6, 600);
  put16(glyf, composite + 8, 550);
  word(glyf, 1 | 2 | 8);
  word(glyf, 1);
  word(glyf, 100);
  word(glyf, 50);
  word(glyf, 8192);
  put32(loca, 12, std::uint32_t(glyf.size()));
  const auto allOff = glyf.size();
  glyf.resize(allOff + 10);
  put16(glyf, allOff, 1);
  put16(glyf, allOff + 6, 1000);
  put16(glyf, allOff + 8, 1000);
  word(glyf, 2);
  word(glyf, 0);
  glyf.insert(glyf.end(), {0, 0, 0});
  word(glyf, 0);
  word(glyf, 500);
  word(glyf, 500);
  word(glyf, 0);
  word(glyf, 1000);
  word(glyf, unsigned(-1000));
  put32(loca, 16, std::uint32_t(glyf.size()));

  if (fullUnicode) {
    cmap.resize(12 + 16 + 3 * 12);
    put16(cmap, 2, 1);
    put16(cmap, 4, 3);
    put16(cmap, 6, 10);
    put32(cmap, 8, 12);
    put16(cmap, 12, 12);
    put32(cmap, 16, 52);
    put32(cmap, 24, 3);
    put32(cmap, 28, 65);
    put32(cmap, 32, 66);
    put32(cmap, 36, 1);
    put32(cmap, 40, 0xe9);
    put32(cmap, 44, 0xe9);
    put32(cmap, 48, 2);
    put32(cmap, 52, 0x1f600);
    put32(cmap, 56, 0x1f600);
    put32(cmap, 60, 3);
  } else {
    constexpr unsigned COUNT = 4;
    cmap.resize(12 + 16 + COUNT * 8);
    put16(cmap, 2, 1);
    put16(cmap, 4, 3);
    put16(cmap, 6, 1);
    put32(cmap, 8, 12);
    put16(cmap, 12, 4);
    put16(cmap, 14, 48);
    put16(cmap, 18, COUNT * 2);
    const unsigned codes[]{65, 66, 0xe9, 0xffff};
    const unsigned ids[]{1, 2, 2, 0};

    for (unsigned index = 0; index < COUNT; ++index) {
      put16(cmap, 12 + 14 + index * 2, codes[index]);
      put16(cmap, 12 + 16 + COUNT * 2 + index * 2, codes[index]);
      put16(cmap, 12 + 16 + COUNT * 4 + index * 2, (ids[index] - codes[index]) & 0xffff);
    }
  }

  struct Table {
    std::uint32_t tag;
    Data data;
  };

  Table tables[]{{0x68656164, head}, {0x68686561, hhea}, {0x6d617870, maxp}, {0x686d7478, hmtx},
                 {0x6c6f6361, loca}, {0x676c7966, glyf}, {0x636d6170, cmap}};
  std::sort(std::begin(tables), std::end(tables), [](const auto &left, const auto &right) {
    return left.tag < right.tag;
  });

  const auto checksum = [](const Data &data) {
    std::uint32_t sum = 0;

    for (std::size_t offset = 0; offset < data.size(); offset += 4) {
      std::uint32_t value = 0;

      for (unsigned byte = 0; byte < 4; ++byte) {
        value = (value << 8) | (offset + byte < data.size() ? data[offset + byte] : 0);
      }

      sum += value;
    }

    return sum;
  };
  Data result(12 + std::size(tables) * 16);
  std::size_t headOffset = 0;
  put32(result, 0, 0x10000);
  put16(result, 4, unsigned(std::size(tables)));
  put16(result, 6, 64);
  put16(result, 8, 2);
  put16(result, 10, 48);

  for (std::size_t index = 0; index < std::size(tables); ++index) {
    while (result.size() % 4) {
      result.push_back(0);
    }

    const auto offset = result.size();
    put32(result, 12 + index * 16, tables[index].tag);
    put32(result, 12 + index * 16 + 4, checksum(tables[index].data));

    if (tables[index].tag == 0x68656164) {
      headOffset = offset;
    }

    put32(result, 12 + index * 16 + 8, std::uint32_t(offset));
    put32(result, 12 + index * 16 + 12, std::uint32_t(tables[index].data.size()));
    result.insert(result.end(), tables[index].data.begin(), tables[index].data.end());
  }

  put32(result, headOffset + 8, 0xb1b0afba - checksum(result));

  return result;
}

} // namespace reader_pdf::test
