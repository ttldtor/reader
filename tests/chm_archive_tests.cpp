// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
// Original synthetic ITSF/ITSP/PMGL fixtures. Run chm_archive_tests without arguments.
// Reads no external files, creates no processes and writes diagnostics only; exit 0 passes, exit 1 fails.

#include "chm/chm_archive.hpp"
#include "reader/document.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <type_traits>

using namespace reader;
using namespace reader::formats::chm;

namespace {
using Bytes = std::vector<std::uint8_t>;
constexpr unsigned CHUNK_BYTES = 1024;
constexpr unsigned NO_CHUNK = 0xffffffffU;
constexpr std::string_view RESET_PATH =
  "::DataSpace/Storage/MSCompressed/Transform/{7FC28940-9D31-11D0-9B27-00A0C91E9C7C}/InstanceData/ResetTable";

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

template <typename Function> void error(ErrorCode code, Function function) {
  try {
    function();
  } catch (const ReaderError &failure) {
    check(failure.code == code, "unexpected ReaderError category");

    return;
  }

  throw std::runtime_error("expected ReaderError was not thrown");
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

Bytes lzxRaw(const Bytes &content) {
  Bytes result;
  std::uint32_t word = 0;
  unsigned used = 0;
  const auto bits = [&](std::uint32_t value, unsigned count) mutable {
    for (unsigned bit = count; bit != 0; --bit) {
      word = (word << 1) | ((value >> (bit - 1)) & 1U);
      ++used;

      if (used == 16) {
        result.push_back(static_cast<std::uint8_t>(word));
        result.push_back(static_cast<std::uint8_t>(word >> 8));
        word = 0;
        used = 0;
      }
    }
  };

  auto write = bits;

  write(0, 1);
  write(3, 3);
  write(static_cast<std::uint32_t>(content.size()) >> 8, 16);
  write(static_cast<std::uint32_t>(content.size()) & 255, 8);
  write(0, 16 - used);

  const auto offsets = result.size();

  result.resize(offsets + 12);
  put32(result, offsets, 1);
  put32(result, offsets + 4, 1);
  put32(result, offsets + 8, 1);
  result.insert(result.end(), content.begin(), content.end());

  if ((content.size() & 1U) != 0) {
    result.push_back(0);
  }

  return result;
}

struct CompressedFixture {
  Fixture file;
  Bytes output;
  std::size_t control{};
  std::size_t table{};
};

CompressedFixture compressedFixture(unsigned controlVersion = 2, bool sentinel = false, std::size_t size = 20) {
  CompressedFixture result;
  Bytes content;
  std::vector<Entry> entries;
  const auto append = [&](std::string name, Bytes bytes) {
    entries.push_back({std::move(name), 0, content.size(), bytes.size()});
    content.insert(content.end(), bytes.begin(), bytes.end());
  };

  result.output.resize(size, 'X');
  result.output[0] = '<';
  result.output.back() = '>';

  const auto stream = lzxRaw(result.output);

  append("::DataSpace/Storage/MSCompressed/Content", stream);
  result.control = content.size();

  Bytes control(28);

  put32(control, 0, 6);
  tag(control, 4, "LZXC");
  put32(control, 8, controlVersion);
  put32(control, 12, controlVersion == 1 ? 32768 : 1);
  put32(control, 16, controlVersion == 1 ? 32768 : 1);
  put32(control, 20, 1);
  append("::DataSpace/Storage/MSCompressed/ControlData", control);
  result.table = content.size();

  Bytes table(sentinel ? 56 : 48);

  put32(table, 0, 2);
  put32(table, 4, sentinel ? 2 : 1);
  put32(table, 8, 8);
  put32(table, 12, 40);
  put64(table, 16, size);
  put64(table, 24, stream.size());
  put64(table, 32, 32768);

  if (sentinel) {
    put64(table, 48, stream.size());
  }

  append(std::string(RESET_PATH), table);
  append("#SYSTEM", Bytes{'s', 'y', 's'});
  entries.push_back({"/index.htm", 1, 0, size});
  result.file = make(entries, content, 3, true);
  result.control += result.file.data;
  result.table += result.file.data;

  return result;
}

void basicContainers() {
  const Bytes payload{'a', 'b', 'c', 's', 'y', 's', 'u'};
  const std::vector<Entry> entries{{"/Folder/index.htm", 0, 0, 3},
                                   {"#SYSTEM", 0, 3, 3},
                                   {"::DataSpace/NameList", 0, 6, 1},
                                   {"/\xd0\xb8.htm", 0, 6, 1}};

  for (unsigned version : {2U, 3U}) {
    for (bool index : {false, true}) {
      auto fixture = make(entries, payload, version, index);
      ChmArchive archive(fixture.bytes);

      check(archive.languageId() == 0x409, "language id differs");
      check(archive.entries().size() == entries.size(), "directory size differs");
      check(archive.contains("folder\\.\\INDEX.HTM"), "normalized case-insensitive lookup failed");
      check(archive.read("/folder/index.htm").data() == fixture.bytes.data() + fixture.data,
            "plain resource was copied rather than borrowed");
      check(archive.read("#SYSTEM").size() == 3, "literal #SYSTEM treated as a fragment");
      check(archive.read("::DataSpace/NameList")[0] == 'u', "literal metadata treated as a scheme");
      check(archive.read("/\xd0\xb8.htm")[0] == 'u', "UTF-8 path was damaged");
      check(!archive.contains("absent.htm"), "missing entry reported present");
      error(ErrorCode::INVALID_DOCUMENT, [&] {
        archive.read("missing");
      });
      error(ErrorCode::INVALID_DOCUMENT, [&] {
        archive.contains("../Folder/index.htm");
      });
    }
  }

  auto fixture = make({{"unknown", 7, 0, 0}}, {});
  ChmArchive unknown(fixture.bytes);

  check(unknown.contains("unknown"), "unknown section should remain enumerable");
  error(ErrorCode::UNSUPPORTED_FORMAT, [&] {
    unknown.read("unknown");
  });
}

void compressedContainers() {
  for (unsigned version : {1U, 2U}) {
    for (bool sentinel : {false, true}) {
      auto fixture = compressedFixture(version, sentinel);
      ChmArchive archive(fixture.file.bytes);
      const auto directory = archive.entries();
      const auto output = archive.read("index.htm");

      check(std::equal(output.begin(), output.end(), fixture.output.begin(), fixture.output.end()),
            "synthetic compressed resource differs");
      check(archive.read("INDEX.HTM").data() == output.data(), "section cache was replaced");
      check(archive.entries().data() == directory.data(), "lazy cache invalidated the directory");
      check(archive.read("#SYSTEM")[0] == 's', "raw metadata failed after decompression");
    }
  }

  auto corrupt = compressedFixture();

  corrupt.file.bytes[corrupt.control + 4] = 'Q';

  ChmArchive lazy(corrupt.file.bytes);

  check(lazy.read("#SYSTEM")[0] == 's', "eager decompression rejected unrelated raw metadata");
  error(ErrorCode::UNSUPPORTED_FORMAT, [&] {
    lazy.read("index.htm");
  });
  error(ErrorCode::UNSUPPORTED_FORMAT, [&] {
    lazy.read("index.htm");
  });

  auto wrongSentinel = compressedFixture(2, true);

  put64(wrongSentinel.file.bytes, wrongSentinel.table + 48, 1);

  ChmArchive sentinel(wrongSentinel.file.bytes);

  error(ErrorCode::INVALID_DOCUMENT, [&] {
    sentinel.read("index.htm");
  });
}

void malformedIndex() {
  const Bytes payload{'a'};

  for (const auto &names : std::vector<std::pair<std::string, std::string>>{
         {"/A.htm", "a.HTM"}, {"/dir/x", "dir\\.\\x"}, {"::DataSpace/X", "/::dataspace/x"}}) {
    auto duplicate = make({{names.first, 0, 0, 1}, {names.second, 0, 0, 1}}, payload);

    error(ErrorCode::INVALID_DOCUMENT, [&] {
      ChmArchive archive(duplicate.bytes);
    });
  }

  for (const auto &name : {std::string("../x"), std::string("a/../x"), std::string("\xc0\xaf"),
                           std::string("\xed\xa0\x80"), std::string("a\0b", 3)}) {
    auto fixture = make({{name, 0, 0, 1}}, payload);

    error(ErrorCode::INVALID_DOCUMENT, [&] {
      ChmArchive archive(fixture.bytes);
    });
  }

  auto fixture = make({{"x", 0, 0, 1}}, payload);
  auto cycle = fixture;

  put32(cycle.bytes, cycle.leaf + 16, 0);
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    ChmArchive archive(cycle.bytes);
  });

  auto free = fixture;

  put32(free.bytes, free.leaf + 4, 1);
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    ChmArchive archive(free.bytes);
  });

  auto geometry = fixture;

  put64(geometry.bytes, 72, std::numeric_limits<std::uint64_t>::max());
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    ChmArchive archive(geometry.bytes);
  });
  geometry = fixture;
  put64(geometry.bytes, 88, std::numeric_limits<std::uint64_t>::max());
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    ChmArchive archive(geometry.bytes);
  });

  std::vector<Entry> entries;

  for (unsigned index = 0; index < 6; ++index) {
    entries.push_back({"x" + std::to_string(index), 0, 0, 1});
  }

  auto quickref = make(entries, payload);

  quickref.bytes[quickref.leaf + CHUNK_BYTES - 4] ^= 1;
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    ChmArchive archive(quickref.bytes);
  });

  for (std::size_t size = 0; size < fixture.bytes.size(); ++size) {
    Bytes truncated(fixture.bytes.begin(), fixture.bytes.begin() + static_cast<std::ptrdiff_t>(size));

    if (size >= fixture.info + 16) {
      put64(truncated, fixture.info + 8, size);
    }

    error(ErrorCode::INVALID_DOCUMENT, [&] {
      ChmArchive archive(truncated);
    });
  }
}

void limitsAndFailures() {
  auto fixture = compressedFixture(2, false, 8192);
  ArchiveLimits limits;

  limits.maxInputBytes = fixture.file.bytes.size() - 1;
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    ChmArchive archive(fixture.file.bytes, limits);
  });
  limits = {};
  limits.maxEntries = 4;
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    ChmArchive archive(fixture.file.bytes, limits);
  });
  limits = {};
  limits.maxIndexBytes = 83;
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    ChmArchive archive(fixture.file.bytes, limits);
  });
  limits = {};
  limits.maxWorkUnits = 0;
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    ChmArchive archive(fixture.file.bytes, limits);
  });
  limits = {};
  limits.maxExpandedBytes = fixture.output.size() - 1;

  ChmArchive expanded(fixture.file.bytes, limits);

  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    expanded.read("index.htm");
  });
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    expanded.read("index.htm");
  });
  limits = {};
  limits.maxWorkUnits = 4000;

  ChmArchive bounded(fixture.file.bytes, limits);

  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    bounded.read("index.htm");
  });
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    bounded.read("index.htm");
  });

  auto invalidExtent = make({{"x", 0, 1, 1}}, Bytes{'x'});

  error(ErrorCode::INVALID_DOCUMENT, [&] {
    ChmArchive archive(invalidExtent.bytes);
  });
  invalidExtent = make({{"x", 0, std::numeric_limits<std::uint64_t>::max(), 1}}, {});
  error(ErrorCode::INVALID_DOCUMENT, [&] {
    ChmArchive archive(invalidExtent.bytes);
  });
}

void malformedStorage() {
  const auto expect32 = [](std::size_t relative, std::uint32_t value, bool control, ErrorCode code) {
    auto fixture = compressedFixture();

    put32(fixture.file.bytes, (control ? fixture.control : fixture.table) + relative, value);

    ChmArchive archive(fixture.file.bytes);

    error(code, [&] {
      archive.read("index.htm");
    });
  };

  expect32(12, 0, true, ErrorCode::INVALID_DOCUMENT);
  expect32(16, 0xffffffffU, true, ErrorCode::INVALID_DOCUMENT);
  expect32(8, 3, true, ErrorCode::UNSUPPORTED_FORMAT);
  expect32(0, 0xffffffffU, true, ErrorCode::INVALID_DOCUMENT);
  expect32(4, 0xffffffffU, false, ErrorCode::INVALID_DOCUMENT);
  expect32(12, 39, false, ErrorCode::INVALID_DOCUMENT);
  expect32(8, 4, false, ErrorCode::UNSUPPORTED_FORMAT);

  auto aligned = compressedFixture(1);

  put32(aligned.file.bytes, aligned.control + 12, 32769);

  ChmArchive interval(aligned.file.bytes);

  error(ErrorCode::INVALID_DOCUMENT, [&] {
    interval.read("index.htm");
  });

  for (auto relative : {16U, 24U, 32U}) {
    auto fixture = compressedFixture();

    put64(fixture.file.bytes, fixture.table + relative, std::numeric_limits<std::uint64_t>::max());

    ChmArchive archive(fixture.file.bytes);
    const auto code = relative == 16   ? ErrorCode::LIMIT_EXCEEDED
                      : relative == 32 ? ErrorCode::UNSUPPORTED_FORMAT
                                       : ErrorCode::INVALID_DOCUMENT;

    error(code, [&] {
      archive.read("index.htm");
    });
  }

  auto tooShort = compressedFixture();

  put64(tooShort.file.bytes, tooShort.table + 16, 19);

  ChmArchive extent(tooShort.file.bytes);

  error(ErrorCode::INVALID_DOCUMENT, [&] {
    extent.read("index.htm");
  });
}

void additionalIndexFailures() {
  auto original = make({{"x", 0, 0, 1}}, Bytes{'x'}, 3, true);

  for (unsigned mutation = 0; mutation < 7; ++mutation) {
    auto fixture = original;

    switch (mutation) {
    case 0:
      put32(fixture.bytes, fixture.directory + 44, 0);
      break;
    case 1:
      put32(fixture.bytes, fixture.directory + 8, 0xffffffffU);
      break;
    case 2:
      put32(fixture.bytes, fixture.directory + 32, NO_CHUNK);
      break;
    case 3:
      put32(fixture.bytes, fixture.directory + 84 + 4, 1); // PMGI quickref/free region.
      break;
    case 4:
      put32(fixture.bytes, fixture.leaf + 4, 0xffffffffU);
      break;
    case 5:
      fixture.bytes[fixture.leaf + CHUNK_BYTES - 2] = 2;
      break;
    default:
      std::fill_n(fixture.bytes.begin() + fixture.leaf + 20, 10, std::uint8_t{0xff}); // Overflowing name ENCINT.
      break;
    }

    error(ErrorCode::INVALID_DOCUMENT, [&] {
      ChmArchive archive(fixture.bytes);
    });
  }

  std::vector<Entry> entries;

  for (unsigned index = 0; index < 100; ++index) {
    entries.push_back({"x" + std::to_string(index), 0, 0, 1});
  }

  auto many = make(entries, Bytes{'x'});
  ArchiveLimits limits;

  limits.maxIndexBytes = 84 + CHUNK_BYTES;
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    ChmArchive archive(many.bytes, limits);
  });
}

void cumulativeLookupBudget() {
  auto fixture = compressedFixture(2, false, 64);
  ArchiveLimits limits;

  limits.maxWorkUnits = 10000;

  ChmArchive archive(fixture.file.bytes, limits);
  const auto retained = archive.read("index.htm");
  const auto directory = archive.entries();
  const auto retainedAddress = retained.data();
  bool exhausted = false;
  unsigned completed = 0;

  for (; completed < 2000; ++completed) {
    try {
      if ((completed & 1U) == 0) {
        check(archive.contains("./././INDEX.HTM"), "repeated contains lookup lost its entry");
      } else {
        check(archive.read("./././INDEX.HTM").data() == retainedAddress, "cached view changed during lookup");
      }
    } catch (const ReaderError &failure) {
      check(failure.code == ErrorCode::LIMIT_EXCEEDED, "cumulative lookup returned an unrelated error");
      exhausted = true;

      break;
    }
  }

  check(exhausted && completed > 1, "cumulative lookup budget was not exhausted by repeated calls");
  check(retained.data() == retainedAddress &&
          std::equal(retained.begin(), retained.end(), fixture.output.begin(), fixture.output.end()),
        "budget failure invalidated a retained decoded view");
  check(archive.entries().data() == directory.data(), "budget failure invalidated the retained directory");
  error(ErrorCode::LIMIT_EXCEEDED, [&] {
    archive.contains("./././INDEX.HTM");
  });
}

void boundedMutations() {
  const auto original = compressedFixture().file.bytes;
  ArchiveLimits limits;

  limits.maxWorkUnits = 100000;

  std::uint32_t random = 0x68c4129U;

  for (unsigned iteration = 0; iteration < 2000; ++iteration) {
    auto input = original;

    random = random * 1664525U + 1013904223U;

    const auto position = random % input.size();

    random = random * 1664525U + 1013904223U;
    input[position] ^= static_cast<std::uint8_t>(1U << (random % 8));

    try {
      ChmArchive archive(input, limits);

      for (const auto &entry : archive.entries()) {
        archive.read(entry.name);
      }
    } catch (const ReaderError &failure) {
      check(failure.code == ErrorCode::INVALID_DOCUMENT || failure.code == ErrorCode::UNSUPPORTED_FORMAT ||
              failure.code == ErrorCode::LIMIT_EXCEEDED,
            "mutation produced an unrelated failure category");
    }
  }
}
} // namespace

static_assert(!std::is_copy_constructible_v<ChmArchive> && !std::is_move_constructible_v<ChmArchive>);

int main() {
  try {
    basicContainers();
    compressedContainers();
    malformedIndex();
    limitsAndFailures();
    malformedStorage();
    additionalIndexFailures();
    cumulativeLookupBudget();
    boundedMutations();
    std::cout << "PASS original CHM v2/v3, PMGL/PMGI, normalization, lazy LZX, reset sentinel, bounds and failures\n";

    return 0;
  } catch (const std::exception &failure) {
    std::cerr << failure.what() << '\n';

    return 1;
  }
}