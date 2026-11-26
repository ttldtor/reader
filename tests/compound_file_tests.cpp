// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "doc/compound_file.hpp"

#include <reader/document.hpp>

#include <algorithm>
#include <iostream>
#include <string>
#include <type_traits>

namespace {
using namespace reader;
using namespace reader::formats::doc;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint32_t FREE = 0xffffffff;
constexpr std::uint32_t END = 0xfffffffe;
constexpr std::uint32_t FAT = 0xfffffffd;
constexpr std::uint32_t DIFAT = 0xfffffffc;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void put16(Bytes &bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value);
  bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

void put32(Bytes &bytes, std::size_t offset, std::uint32_t value) {
  put16(bytes, offset, static_cast<std::uint16_t>(value));
  put16(bytes, offset + 2, static_cast<std::uint16_t>(value >> 16));
}

void put64(Bytes &bytes, std::size_t offset, std::uint64_t value) {
  put32(bytes, offset, static_cast<std::uint32_t>(value));
  put32(bytes, offset + 4, static_cast<std::uint32_t>(value >> 32));
}

struct Fixture {
  std::size_t unit;
  Bytes bytes;

  Fixture(bool version4, std::size_t count) : unit(version4 ? 4096 : 512), bytes((count + 1) * unit) {
    const Bytes signature{0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};

    std::copy(signature.begin(), signature.end(), bytes.begin());
    put16(bytes, 24, 0x3e);
    put16(bytes, 26, version4 ? 4 : 3);
    put16(bytes, 28, 0xfffe);
    put16(bytes, 30, version4 ? 12 : 9);
    put16(bytes, 32, 6);
    put32(bytes, 40, version4 ? 1 : 0);
    put32(bytes, 44, 1);
    put32(bytes, 48, 1);
    put32(bytes, 56, 4096);
    put32(bytes, 60, END);
    put32(bytes, 68, END);

    for (std::size_t i = 0; i < 109; ++i) {
      put32(bytes, 76 + i * 4, FREE);
    }

    put32(bytes, 76, 0);

    for (std::size_t i = 0; i < unit / 4; ++i) {
      put32(bytes, unit + i * 4, FREE);
    }

    fat(0, FAT);
    fat(1, END);
    entry(0, u"Root Entry", 5, END, 0);
    put32(bytes, directoryOffset(0) + 76, 1);
  }

  std::size_t directoryOffset(std::uint32_t id) const {
    return 2 * unit + id * 128;
  }

  void fat(std::uint32_t id, std::uint32_t value) {
    put32(bytes, unit + id * 4, value);
  }

  void entry(std::uint32_t id, std::u16string_view name, std::uint8_t type, std::uint32_t start, std::uint64_t size) {
    const auto offset = directoryOffset(id);

    std::fill_n(bytes.begin() + static_cast<std::ptrdiff_t>(offset), 128, std::uint8_t{0});

    for (std::size_t i = 0; i < name.size(); ++i) {
      put16(bytes, offset + i * 2, name[i]);
    }

    put16(bytes, offset + 64, static_cast<std::uint16_t>((name.size() + 1) * 2));
    bytes[offset + 66] = type;
    bytes[offset + 67] = 1;
    put32(bytes, offset + 68, FREE);
    put32(bytes, offset + 72, FREE);
    put32(bytes, offset + 76, FREE);
    put32(bytes, offset + 116, start);
    put64(bytes, offset + 120, size);
  }
};

Fixture regular(bool version4 = false) {
  Fixture fixture(version4, version4 ? 3 : 10);
  const auto count = 4096 / fixture.unit;

  fixture.entry(1, u"WordDocument", 2, 2, 4096);

  for (std::size_t i = 0; i < count; ++i) {
    fixture.fat(static_cast<std::uint32_t>(2 + i), i + 1 == count ? END : static_cast<std::uint32_t>(3 + i));
  }

  for (std::size_t i = 0; i < 4096; ++i) {
    fixture.bytes[3 * fixture.unit + i] = static_cast<std::uint8_t>(i % 251);
  }

  return fixture;
}

Fixture mini(bool version4 = false) {
  Fixture fixture(version4, 4);

  fixture.entry(0, u"Root Entry", 5, 3, 128);
  put32(fixture.bytes, fixture.directoryOffset(0) + 76, 1);
  fixture.entry(1, u"0Table", 2, 0, 67);
  put32(fixture.bytes, 60, 2);
  put32(fixture.bytes, 64, 1);
  fixture.fat(2, END);
  fixture.fat(3, END);

  for (std::size_t i = 0; i < fixture.unit / 4; ++i) {
    put32(fixture.bytes, 3 * fixture.unit + i * 4, FREE);
  }

  put32(fixture.bytes, 3 * fixture.unit, 1);
  put32(fixture.bytes, 3 * fixture.unit + 4, END);

  for (std::size_t i = 0; i < 67; ++i) {
    fixture.bytes[4 * fixture.unit + i] = static_cast<std::uint8_t>(i + 1);
  }

  return fixture;
}

template <typename F> void rejects(F operation, ErrorCode code = ErrorCode::INVALID_DOCUMENT) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == code, error.what());

    return;
  }

  throw std::runtime_error("Malformed or over-limit CFB accepted");
}

void regularAndMiniOwnership() {
  static_assert(!std::is_copy_constructible_v<CompoundFile>);
  static_assert(!std::is_move_constructible_v<CompoundFile>);

  for (const auto version4 : {false, true}) {
    Bytes owned;

    {
      auto fixture = regular(version4);
      CompoundFile file(fixture.bytes);

      check(file.hasStream(u"wordDOCUMENT"), "ASCII name folding");
      check(!file.hasStream(u"1Table"), "Missing stream reported present");
      owned = file.readStream(u"WORDDOCUMENT");
      check(file.readStream(u"WordDocument") == owned, "Repeated reads preserve bytes");
      rejects([&] {
        file.readStream(u"Missing");
      });
    }

    check(owned.size() == 4096 && owned[4095] == 4095 % 251, "Owned bytes must outlive CFB and input");

    auto fixture = mini(version4);
    CompoundFile file(fixture.bytes);
    const auto data = file.readStream(u"0table");

    check(data.size() == 67 && data.front() == 1 && data.back() == 67, "Two-sector mini stream payload");
  }

  auto fixture = regular();

  put32(fixture.bytes, fixture.directoryOffset(1) + 124, 0xdeadbeef);

  CompoundFile file(fixture.bytes);

  check(file.readStream(u"WordDocument").size() == 4096, "Old v3 high size DWORD must be ignored");
}

void rootScopeAndDuplicates() {
  auto fixture = mini();

  fixture.entry(1, u"Embedded", 1, END, 0);
  put32(fixture.bytes, fixture.directoryOffset(1) + 76, 2);
  fixture.entry(2, u"WordDocument", 2, 0, 67);

  CompoundFile nestedOnly(fixture.bytes);

  check(!nestedOnly.hasStream(u"WordDocument"), "Nested OLE document must not become root document");
  rejects([&] {
    nestedOnly.readStream(u"WordDocument");
  });

  fixture.entry(3, u"WordDocument", 2, 0, 67);
  put32(fixture.bytes, fixture.directoryOffset(1) + 72, 3);

  CompoundFile rootAndNested(fixture.bytes);

  check(rootAndNested.readStream(u"WordDocument").size() == 67, "Nested duplicate must not shadow root");

  fixture.entry(1, u"wordDOCUMENT", 2, 0, 67);
  put32(fixture.bytes, fixture.directoryOffset(1) + 72, 3);
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });

  fixture = regular();
  put32(fixture.bytes, fixture.directoryOffset(1) + 68, 1);
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });
}

void malformedChains() {
  auto fixture = regular();

  fixture.fat(9, 2);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"WordDocument");
  });

  fixture = regular();
  fixture.fat(2, 2);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"WordDocument");
  });

  fixture = regular();
  fixture.fat(2, 100);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"WordDocument");
  });

  fixture = regular();
  fixture.fat(2, END);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"WordDocument");
  });

  fixture = regular();
  put32(fixture.bytes, fixture.directoryOffset(1) + 116, 0);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"WordDocument");
  });

  fixture = regular();
  fixture.fat(1, 1);
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });

  fixture = mini();
  put32(fixture.bytes, 3 * fixture.unit + 4, 0);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"0Table");
  });

  fixture = mini();
  put32(fixture.bytes, fixture.directoryOffset(1) + 116, 2);
  put32(fixture.bytes, 3 * fixture.unit + 8, END);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"0Table");
  });

  fixture = mini();
  fixture.entry(2, u"1Table", 2, 0, 67);
  put32(fixture.bytes, fixture.directoryOffset(1) + 72, 2);

  CompoundFile shared(fixture.bytes);

  shared.readStream(u"0Table");
  rejects([&] {
    shared.readStream(u"1Table");
  });
}

void metadataAliases() {
  auto fixture = regular();

  put32(fixture.bytes, fixture.directoryOffset(0) + 116, 2);
  put32(fixture.bytes, fixture.directoryOffset(0) + 120, 4096);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"WordDocument");
  });

  fixture = regular();
  put32(fixture.bytes, 60, 2);
  put32(fixture.bytes, 64, 8);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"WordDocument");
  });

  fixture = regular();
  fixture.bytes.resize(12 * fixture.unit);
  fixture.fat(10, END);
  put32(fixture.bytes, 60, 10);
  put32(fixture.bytes, 64, 1);
  put32(fixture.bytes, fixture.directoryOffset(0) + 116, 2);
  put32(fixture.bytes, fixture.directoryOffset(0) + 120, 4096);
  std::fill_n(fixture.bytes.begin() + 11 * fixture.unit, fixture.unit, std::uint8_t{0xff});
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"WordDocument");
  });
}

void malformedGeometryAndSizes() {
  for (const auto size : {std::size_t{0}, std::size_t{511}, std::size_t{1024}, std::size_t{5631}}) {
    auto fixture = regular();

    fixture.bytes.resize(size);
    rejects([&] {
      CompoundFile file(fixture.bytes);
      file.readStream(u"WordDocument");
    });
  }

  auto fixture = regular();

  fixture.bytes[0] = 0;
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });

  fixture = regular();
  put16(fixture.bytes, 30, 12);
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });

  fixture = regular();
  put16(fixture.bytes, fixture.directoryOffset(1) + 64, 65);
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });

  fixture = regular(true);
  put64(fixture.bytes, fixture.directoryOffset(1) + 120, 0xffffffffffffffffULL);
  rejects(
    [&] {
      CompoundFile file(fixture.bytes);
      file.readStream(u"WordDocument");
    },
    ErrorCode::LIMIT_EXCEEDED);

  fixture = regular();
  put32(fixture.bytes, fixture.directoryOffset(1) + 120, 4097);
  rejects([&] {
    CompoundFile file(fixture.bytes);
    file.readStream(u"WordDocument");
  });

  fixture = regular();
  put32(fixture.bytes, fixture.directoryOffset(1) + 120, 0);
  put32(fixture.bytes, fixture.directoryOffset(1) + 116, END);

  CompoundFile empty(fixture.bytes);

  check(empty.readStream(u"WordDocument").empty(), "Empty stream with ENDOFCHAIN");
}

void admissionAndWorkLimits() {
  auto fixture = regular();
  CompoundLimits limits;

  limits.maxInputBytes = fixture.bytes.size() - 1;
  rejects(
    [&] {
      CompoundFile file(fixture.bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxDirectoryEntries = 3;
  rejects(
    [&] {
      CompoundFile file(fixture.bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxStreamBytes = 4095;
  rejects(
    [&] {
      CompoundFile file(fixture.bytes, limits);
      file.readStream(u"WordDocument");
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxReadBytes = 8191;

  CompoundFile reads(fixture.bytes, limits);

  check(reads.readStream(u"WordDocument").size() == 4096, "First cumulative read");
  rejects(
    [&] {
      reads.readStream(u"WordDocument");
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxChainSteps = 18;
  rejects(
    [&] {
      CompoundFile file(fixture.bytes, limits);
      file.readStream(u"WordDocument");
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxChainSteps = 19;

  CompoundFile exact(fixture.bytes, limits);

  check(exact.readStream(u"WordDocument").size() == 4096, "Exact traversal limit");
  rejects(
    [&] {
      exact.readStream(u"WordDocument");
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxChainSteps = 0;
  rejects(
    [&] {
      CompoundFile file(fixture.bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);

  fixture = mini();
  limits = {};
  limits.maxStreamBytes = 127;
  rejects(
    [&] {
      CompoundFile file(fixture.bytes, limits);
      file.readStream(u"0Table");
    },
    ErrorCode::LIMIT_EXCEEDED);
}

void partialFinalPayload() {
  for (const auto version4 : {false, true}) {
    auto fixture = regular(version4);
    const auto oldCount = 4096 / fixture.unit;
    const auto last = static_cast<std::uint32_t>(2 + oldCount);
    constexpr std::size_t PAYLOAD_BYTES = 4096 + 123;
    Bytes expected(PAYLOAD_BYTES);

    fixture.bytes.resize((static_cast<std::size_t>(last) + 2) * fixture.unit);
    fixture.fat(last - 1, last);
    fixture.fat(last, END);
    put32(fixture.bytes, fixture.directoryOffset(1) + 120, PAYLOAD_BYTES);

    for (std::size_t i = 0; i < PAYLOAD_BYTES; ++i) {
      expected[i] = static_cast<std::uint8_t>(i % 251);
    }

    std::copy(expected.begin() + 4096, expected.end(),
              fixture.bytes.begin() + static_cast<std::ptrdiff_t>((static_cast<std::size_t>(last) + 1) * fixture.unit));
    fixture.bytes.resize((static_cast<std::size_t>(last) + 1) * fixture.unit + 123);

    {
      CompoundFile file(fixture.bytes);

      check(file.readStream(u"WordDocument") == expected, "Missing final padding must preserve every payload byte");
    }

    auto middle = fixture;

    put32(middle.bytes, middle.directoryOffset(1) + 116, last);
    middle.fat(last, 2);
    middle.fat(last - 1, END);
    rejects([&] {
      CompoundFile file(middle.bytes);
      file.readStream(u"WordDocument");
    });

    fixture.bytes.pop_back();
    rejects([&] {
      CompoundFile file(fixture.bytes);
      file.readStream(u"WordDocument");
    });

    fixture = mini(version4);
    fixture.bytes.resize(4 * fixture.unit + 128);

    {
      CompoundFile file(fixture.bytes);
      const auto stream = file.readStream(u"0Table");

      check(stream.size() == 67 && stream.back() == 67, "Partial root-mini final padding");
    }

    fixture.bytes.pop_back();
    rejects([&] {
      CompoundFile file(fixture.bytes);
    });
  }

  auto fixture = regular();

  fixture.bytes.push_back(0xa5);

  CompoundFile unusedTail(fixture.bytes);

  check(unusedTail.readStream(u"WordDocument").size() == 4096, "Unused trailing bytes cannot become stream payload");
}

void partialMetadataRejects() {
  auto fixture = regular();
  Bytes metadata(fixture.bytes.begin() + 512, fixture.bytes.begin() + 1024);

  fixture.bytes.resize(12 * fixture.unit);
  std::copy(metadata.begin(), metadata.end(), fixture.bytes.begin() + 11 * fixture.unit);
  put32(fixture.bytes, 76, 10);
  put32(fixture.bytes, 11 * fixture.unit, FREE);
  put32(fixture.bytes, 11 * fixture.unit + 10 * 4, FAT);
  fixture.bytes.resize(11 * fixture.unit + 128);
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });

  fixture = regular();
  metadata.assign(fixture.bytes.begin() + 2 * fixture.unit, fixture.bytes.begin() + 3 * fixture.unit);
  fixture.bytes.resize(12 * fixture.unit);
  std::copy(metadata.begin(), metadata.end(), fixture.bytes.begin() + 11 * fixture.unit);
  fixture.fat(1, FREE);
  fixture.fat(10, END);
  put32(fixture.bytes, 48, 10);
  fixture.bytes.resize(11 * fixture.unit + 128);
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });

  fixture = mini();
  metadata.assign(fixture.bytes.begin() + 3 * fixture.unit, fixture.bytes.begin() + 4 * fixture.unit);
  fixture.bytes.resize(6 * fixture.unit);
  std::copy(metadata.begin(), metadata.end(), fixture.bytes.begin() + 5 * fixture.unit);
  fixture.fat(2, FREE);
  fixture.fat(4, END);
  put32(fixture.bytes, 60, 4);
  fixture.bytes.resize(5 * fixture.unit + 128);
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });

  fixture = Fixture(false, 3);
  put32(fixture.bytes, fixture.directoryOffset(0) + 76, FREE);
  put32(fixture.bytes, 68, 2);
  put32(fixture.bytes, 72, 1);
  fixture.fat(2, DIFAT);
  std::fill_n(fixture.bytes.begin() + 3 * fixture.unit, fixture.unit, std::uint8_t{0xff});
  put32(fixture.bytes, 4 * fixture.unit - 4, END);
  fixture.bytes.resize(3 * fixture.unit + 128);
  rejects([&] {
    CompoundFile file(fixture.bytes);
  });
}

void extendedDifat() {
  constexpr std::size_t UNIT = 512;
  constexpr std::size_t FAT_COUNT = 110;
  Fixture fixture(false, 14000);

  put32(fixture.bytes, 44, FAT_COUNT);
  put32(fixture.bytes, 48, 111);
  put32(fixture.bytes, 68, 110);
  put32(fixture.bytes, 72, 1);

  for (std::size_t i = 0; i < 109; ++i) {
    put32(fixture.bytes, 76 + 4 * i, static_cast<std::uint32_t>(i));
  }

  std::fill(fixture.bytes.begin() + UNIT, fixture.bytes.begin() + (FAT_COUNT + 1) * UNIT, std::uint8_t{0xff});

  const auto setFat = [&](std::size_t id, std::uint32_t value) {
    put32(fixture.bytes, (id / 128 + 1) * UNIT + (id % 128) * 4, value);
  };

  for (std::size_t i = 0; i < FAT_COUNT; ++i) {
    setFat(i, FAT);
  }

  setFat(110, DIFAT);
  setFat(111, END);
  std::fill_n(fixture.bytes.begin() + 111 * UNIT, UNIT, std::uint8_t{0xff});
  put32(fixture.bytes, 111 * UNIT, 109);
  put32(fixture.bytes, 112 * UNIT - 4, END);

  // Move the original directory entries to their new physical directory sector.
  Fixture source(false, 2);

  source.entry(1, u"Data", 2, END, 0);
  std::copy_n(source.bytes.begin() + 2 * UNIT, UNIT, fixture.bytes.begin() + 112 * UNIT);

  CompoundFile file(fixture.bytes);

  check(file.hasStream(u"Data") && file.readStream(u"Data").empty(), "External DIFAT FAT entry");
  put32(fixture.bytes, 112 * UNIT - 4, 110);
  rejects([&] {
    CompoundFile cyclic(fixture.bytes);
  });
  put32(fixture.bytes, 112 * UNIT - 4, END);
  put32(fixture.bytes, 111 * UNIT, 0);
  rejects([&] {
    CompoundFile duplicate(fixture.bytes);
  });
}
} // namespace

int main() {
  try {
    partialFinalPayload();
    partialMetadataRejects();
    regularAndMiniOwnership();
    rootScopeAndDuplicates();
    malformedChains();
    metadataAliases();
    malformedGeometryAndSizes();
    admissionAndWorkLimits();
    extendedDifat();
    std::cout << "CFB original fixtures: v3/v4 regular+mini, DIFAT, ownership, root scope, malformed chains and bounds "
                 "passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
