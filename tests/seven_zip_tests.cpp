// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/comic.hpp"
#include "seven_zip_archive.hpp"
#include "seven_zip_budget.h"

#include <algorithm>
#include <chrono>
#include <clocale>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <miniz.h>
#include <stdexcept>

#ifndef _WIN32
#  include <locale.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace reader;
using namespace reader::formats;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class Fixtures {
public:
  Fixtures()
      : root(
          fs::temp_directory_path() /
          ("reader-seven-zip-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create owned7z fixture directory");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root.parent_path() == fs::temp_directory_path() &&
        root.filename().string().starts_with("reader-seven-zip-tests-")) {
      fs::remove_all(root, ignored);
    }
  }

  fs::path root;
};

std::vector<std::uint8_t> unhex(std::string_view text) {
  std::vector<std::uint8_t> result;

  for (std::size_t index = 0; index < text.size(); index += 2) {
    const auto digit = [](char value) {
      return value <= '9' ? value - '0' : value - 'a' + 10;
    };

    result.push_back(static_cast<std::uint8_t>((digit(text[index]) << 4) | digit(text[index + 1])));
  }

  return result;
}

void write(const fs::path &path, const std::vector<std::uint8_t> &bytes) {
  std::ofstream output(path, std::ios::binary);

  output.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  check(static_cast<bool>(output), "Cannot write owned7z fixture");
}

std::string repeated(std::string_view value, int count) {
  std::string result;

  for (int index = 0; index < count; ++index) {
    result += value;
  }

  return result;
}

template <typename Action> void rejects(Action action, ErrorCode expected, const char *message) {
  try {
    action();
  } catch (const ReaderError &error) {
    if (error.code == expected) {
      return;
    }

    throw std::runtime_error(std::string(message) + ": wrong error: " + error.what());
  }

  throw std::runtime_error(message);
}

// Original payloads and names, encoded once with the7-Zip fixture-generation tool.
// No7-Zip source or executable is required to build/run these tests.
// All file contents are short original markers rather than borrowed comic pages.
constexpr std::string_view LZMA2_SOLID =
  "377abcaf271c0004079232aedd0000000000000022000000000000009c3af19de003bb00495d002a114601dca5e18368aa72485c790fb8ba"
  "42cd456d768f6793b82dc87004de2a483fb36d3c43f8b3b2275012e8ab28a717ca70f5b1b5601e9907fd1a91c0d07cc3045e6dc8f0c63400"
  "000000813307ae0fd2ce573d40c090d2ff7d694d8f7f16c466b0d5eb96d7eff7edebe07cbdc12f7641376ff8731e7dc7f45fc63f051bc9f0"
  "f57d424c8034aceb610d3401b2908540de5ae5529c576fdb492ae1a6965bcf521897f5991a93657d5eddf7b9beb3e9793d87c451d2a97442"
  "ed42807d05560ebfaffa642eaba6b922b5d218155f75d0eebe6bb118001706510109808c00070b01000123030101055d001000000c80c60a"
  "017dd61ca30000";

constexpr std::string_view LZMA_NOSOLID =
  "377abcaf271c0004e845aba0f5000000000000002200000000000000b4242d7c002a114601dca5e18368aa71eaa6900000002a15c602ad4e"
  "cc3ab38dd9a4a030000000279c89268d0b87ff2992fd0a80292a1ab0600568ac623a01620c561bc101ae88f224d0a26bf80000002312468a"
  "d3bc8ce08ca5a0932b5bad4fde2918e021da54f1a280000000813307ae6dbf84bf87070a82353ef3ad1d272c74e3b6720bb4706102b7264c"
  "c2cb944923e470abd940d3d02dac8098b85f3932d231b48eb3eef153aecff28c965ac33a955fbd9d5ea71d409043b919e9158f43bf14036b"
  "943779de62b1dc4fe49573ace281a3d8b3fb6a609b78690a359afaa906eef68013d613b7cb0b633bbf5df7cdd1cc386215547f2000170667"
  "0109808e00070b01000123030101055d001000000c80e60a01e2ce65490000";

constexpr std::string_view COPY =
  "377abcaf271c00046851ff93bc03000000000000d600000000000000ec71945954454e5f504147455f54454e5f504147455f54454e5f5041"
  "47455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f50414745"
  "5f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54"
  "454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e"
  "5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f504147455f54454e5f50"
  "4147455f54454e5f504147455f54454e5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147"
  "455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f"
  "54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f5457"
  "4f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f"
  "504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f504147455f54574f5f5041"
  "47455f54574f5f504147455f4f726967696e616c20707269766174652066697874757265206d657461646174612e0d0a46495253545f554e"
  "49434f44455f504147455f46495253545f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f46495253545f55"
  "4e49434f44455f504147455f46495253545f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f46495253545f"
  "554e49434f44455f504147455f46495253545f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f4649525354"
  "5f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f46495253"
  "545f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f464952"
  "53545f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f4649"
  "5253545f554e49434f44455f504147455f46495253545f554e49434f44455f504147455f010406000409810e810e24817c00070b04000101"
  "000101000101000101000c810e810e24817c00080a01cc10bd8db1f0a0fa2f41ca769662ad0c00000504190d000000000000000000000000"
  "00114700310030002e0062006d007000000032002e0062006d00700000006e006f00740065002e0074007800740000003a043e043c043804"
  "3a0441042f0031002e0062006d00700000001904000000001422010090b4a5528a7ddd0190b4a5528a7ddd0190b4a5528a7ddd01aadba552"
  "8a7ddd0115120100200000002000000020000000200000000000";

constexpr std::string_view ENCRYPTED_HEADER =
  "377abcaf271c0004d5e185a510010000000000003e00000000000000131f491c19b8a61eccc1b8b80dd239d54bfc33c4df84d4729eaeeeaf"
  "2e5de023d0fc2e69fe97e36d160ad0bd6552fc1e5a66e593d33072a50e25bcb8e6172546493915bc1861ad7419789bf01a387ba7f77a775f"
  "617ccb8b0e11a93ac417311d9312351a350188e9decc4230a2038eef8c8a2715f8287cc94555620bd4be8b608062613791123d1cd1f32feb"
  "2266b824afb7e00e217353e91dde2e88c404e59fe6175f1d717f192b073a6668a23b29fb3c97436fd7ba34a1b5dcb8fe6da82633ef16bfa1"
  "f55b5f3170a1e0511d9b812c5f75c9f37d9afb4d82dedb11a3dbbcfff8ee09800b0212c00399d25c9b409fe8e3e9e16758159b5f72e3a932"
  "a97fac759df97a49fba84d79e7ec253e0a8f04df546ecd46170660010980b000070b0100022406f1070112530fa69a2d7fd072075a7e7135"
  "1a75420fc823030101055d0010000001000c80a480e60a0167f4e1f90000";

constexpr std::string_view ENCRYPTED_DATA =
  "377abcaf271c000419fefc2c04010000000000002200000000000000669c766ff0ed45d464fa2368e4906002178e84ba7018adbff5dd19d2"
  "a7d8f9d85d2beae8534f94f28534f445bf816c8e5910b85ec9e92832bb48664b11b866cf8171e864237dc7652e84cc4ca23daece626d35c7"
  "a2f33a0f0110ed8e2667c96ddc271ccb0000813307ae0fd38fe3fd40bb94643b39a47ae76a20fb8c05d3bf18aee8a998c5439e7518545eff"
  "c7ae15c19021e0fb22ad75e65172b425a7a73cee12d7a95c6f19371014e9505d5b8e1ab92c2e71f66e968be3d16e04f32a6700d0e3556e87"
  "1c79b9ff22666e99adce2d3758ee822ec5d2399300e7246454b3c3b1522997ae31fb8ec8cd4c225567e51c0585a2f67e2c7fad941ab9a3f6"
  "90542709a1cd9aaf1a7697bb170660010980a400070b01000123030101055d001000000c80e60a01998e3f410000";

constexpr std::string_view PPMD =
  "377abcaf271c00041fe7b408e30000000000000022000000000000008ffe0a470053f00ba31267683680b4c65c181f2c7e530060bcd6cf6b"
  "2949ee464966f5f55e4822e9170b686997c6ccdf0117d058e84c2f70f3ff690b9e5abe97f1b0839cf2bbf31cdd8d6a03ccd4fc98438d07c7"
  "9daafc1ad4f5000000813307ae0fd31bc2bd40c090d343c52a2c6ea09f7b6aed4bd0dbb829b7f08efcef5106d8f598df76b5587bca986911"
  "137c7fa620eb7b76c23d71b68b59ff912f6373d2a72cf260f49c3a2098ad371f808fa091febe0a5e48386425a0d8a667fec7da9c69d12805"
  "d2885ac7c73cadc44a1702d84040a683d78bb56299c4bafe5d393080f2526088b23c001706570109808c00070b01000123030101055d0010"
  "00000c80c60a010497d4f40000";

constexpr std::string_view ZERO_CRC =
  "377abcaf271c00040aaeddb504000000000000004a00000000000000641f91cd9d0ad96d0104060001090400070b01000101000c0400080a"
  "0100000000000005011113007a00650072006f002e0062006d00700000001900140a010073c29d8c8a7ddd0115060100200000000000";

constexpr std::string_view DIRECTORY_COPY =
  "377abcaf271c0004a809acb002000000000000008200000000000000ed6898b64142010406000209010100070b02000101000101000c0101"
  "00080a018b9ed9d331cfd04a000005030e01801902000011250065006d00700074007900000061002e0062006d007000000062002e006200"
  "6d0070000000141a0100448dc6b38b7ddd016ca2c6b38b7ddd01a0b7c6b38b7ddd01150e01001000000020000000200000000000";

// Original LZMA2 page with widened dictionary property and recomputed header checksums.
constexpr std::string_view LARGE_DICTIONARY =
  "377abcaf271c00043081326018000000000000005a00000000000000d9bc1096e0010d00105d002a114601dca5e18368aa71eaa690000000"
  "0104060001091800070b010001212101160c810e00080a01cc10bd8d00000501190b0000000000000000000000110f00310030002e006200"
  "6d0070000000190400000000140a010090b4a5528a7ddd0115060100200000000000";

std::string payload(std::string_view name) {
  if (name == "10.bmp") {
    return repeated("TEN_PAGE_", 30);
  }

  if (name == "2.bmp") {
    return repeated("TWO_PAGE_", 30);
  }

  if (name == "note.txt") {
    return "Original private fixture metadata.\r\n";
  }

  if (name == "комикс/1.bmp") {
    return repeated("FIRST_UNICODE_PAGE_", 20);
  }

  throw std::runtime_error("7z member name changed");
}

void roundTrip(const fs::path &root, std::string_view fixture, const char *fileName) {
  const auto path = root / fileName;

  write(path, unhex(fixture));

  const auto index = inspectSevenZip(path, {});

  check(index.members.size() == 4, "7z member count changed");

  for (std::size_t reverse = index.members.size(); reverse != 0; --reverse) {
    const auto ordinal = reverse - 1;
    const auto &member = index.members[ordinal];
    const auto bytes = readSevenZipPage(path, ordinal, member.name, member.bytes, {}, {});
    const auto expected = payload(member.name);

    check(!member.directory && bytes.size() == expected.size() &&
            std::equal(bytes.begin(), bytes.end(), expected.begin()),
          "7z Copy/LZMA/LZMA2 page payload mismatch");
  }

  auto left = std::async(std::launch::async, [&] {
    const auto &member = index.members[0];

    return readSevenZipPage(path, 0, member.name, member.bytes, {}, {});
  });
  auto right = std::async(std::launch::async, [&] {
    const auto ordinal = index.members.size() - 1;
    const auto &member = index.members[ordinal];

    return readSevenZipPage(path, ordinal, member.name, member.bytes, {}, {});
  });

  check(left.get().size() == index.members[0].bytes && right.get().size() == index.members.back().bytes,
        "Concurrent7z cursors shared mutable state");
}

void put32(std::vector<std::uint8_t> &bytes, std::size_t offset, std::uint32_t value) {
  for (unsigned part = 0; part < 4; ++part) {
    bytes[offset + part] = static_cast<std::uint8_t>(value >> (part * 8));
  }
}

std::vector<std::uint8_t> excessiveHeader() {
  // MainStreamsInfo -> PackInfo, with 2^24 pack streams and no payload.
  // The codec requests a huge table before reaching the absent size values.
  const auto header = unhex("01040600e1000000090000");
  auto result = unhex("377abcaf271c0004000000000000000000000000000000000000000000000000");

  put32(result, 20, static_cast<std::uint32_t>(header.size()));
  put32(result, 28, static_cast<std::uint32_t>(mz_crc32(0, header.data(), header.size())));
  put32(result, 8, static_cast<std::uint32_t>(mz_crc32(0, result.data() + 12, 20)));
  result.insert(result.end(), header.begin(), header.end());

  return result;
}

void fixHeaderCrc(std::vector<std::uint8_t> &bytes) {
  std::uint64_t offset{}, size{};

  for (unsigned part = 0; part < 8; ++part) {
    offset |= std::uint64_t(bytes[12 + part]) << (part * 8);
    size |= std::uint64_t(bytes[20 + part]) << (part * 8);
  }

  check(offset + 32 <= bytes.size() && size <= bytes.size() - offset - 32, "Fixture next-header range changed");
  put32(bytes, 28, static_cast<std::uint32_t>(mz_crc32(0, bytes.data() + offset + 32, static_cast<std::size_t>(size))));
  put32(bytes, 8, static_cast<std::uint32_t>(mz_crc32(0, bytes.data() + 12, 20)));
}

void replaceName(std::vector<std::uint8_t> &bytes, std::string_view original, std::string_view replacement) {
  check(original.size() == replacement.size(), "Fixture mutation requires equal UTF16 sizes");

  std::vector<std::uint8_t> needle;

  for (const auto ch : original) {
    needle.push_back(static_cast<std::uint8_t>(ch));
    needle.push_back(0);
  }

  const auto found = std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end());

  check(found != bytes.end(), "Fixture UTF16 name absent");

  for (std::size_t index = 0; index < replacement.size(); ++index) {
    found[static_cast<std::ptrdiff_t>(2 * index)] = static_cast<std::uint8_t>(replacement[index]);
  }

  fixHeaderCrc(bytes);
}

void sourceIntegration(const fs::path &root) {
  const auto path = root / "renamed-comic.bin";

  write(path, unhex(LZMA2_SOLID));

  const auto source = openComic(path);

  check(isComicPath(path) && source->kind() == ComicKind::CB7 && source->pages().size() == 3 &&
          source->pages()[0].id == "2.bmp" && source->pages()[1].id == "10.bmp" &&
          source->pages()[2].id == "комикс/1.bmp",
        "CB7 detection/natural Unicode order did not use ComicSource");

  const auto expected = payload("комикс/1.bmp");
  const auto bytes = source->readPage(2);

  check(bytes.size() == expected.size() && std::equal(bytes.begin(), bytes.end(), expected.begin()),
        "CB7 ComicSource ordinal did not retain archive-order identity");
  write(path, unhex(DIRECTORY_COPY));

  const auto directory = openComic(path);

  check(directory->pages().size() == 2 && directory->pages()[0].id == "a.bmp" &&
          directory->readPage(0) == std::vector<std::uint8_t>{'A'},
        "7z directory member shifted indexed file ordinals");

  for (const auto *name : {"../ab", "/root", "C:/ab"}) {
    auto invalidPath = unhex(DIRECTORY_COPY);

    replaceName(invalidPath, "a.bmp", name);
    write(path, invalidPath);
    rejects(
      [&] {
        openComic(path);
      },
      ErrorCode::INVALID_DOCUMENT, "Unsafe 7z member escaped path validation");
  }

  auto unsafe = unhex(DIRECTORY_COPY);

  replaceName(unsafe, "a.bmp", "B.bmp");
  write(path, unsafe);
  rejects(
    [&] {
      openComic(path);
    },
    ErrorCode::INVALID_DOCUMENT, "Case-ambiguous7z member identities were accepted");
}

void limits(const fs::path &root) {
  const auto path = root / "limits.cb7";

  write(path, unhex(LZMA2_SOLID));

  const auto index = inspectSevenZip(path, {});
  ComicLimits limits;

  limits.maxSevenZipMemoryBytes = 1;
  rejects(
    [&] {
      inspectSevenZip(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "7z initial header allocation bypassed memory budget");

  const auto headerPath = root / "header-allocation-bomb.cb7";

  write(headerPath, excessiveHeader());
  limits.maxSevenZipMemoryBytes = 1024 * 1024;
  rejects(
    [&] {
      inspectSevenZip(headerPath, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "7z attacker-controlled header table bypassed allocation admission");

  limits = {};
  const auto dictionaryPath = root / "large-dictionary.cb7";

  write(dictionaryPath, unhex(LARGE_DICTIONARY));

  const auto dictionaryIndex = inspectSevenZip(dictionaryPath, {});
  const auto &dictionaryMember = dictionaryIndex.members[0];

  limits.maxSevenZipMemoryBytes = 1024 * 1024;
  rejects(
    [&] {
      readSevenZipPage(dictionaryPath, 0, dictionaryMember.name, dictionaryMember.bytes, limits, {});
    },
    ErrorCode::LIMIT_EXCEEDED, "7z LZMA dictionary bypassed memory admission");
  limits = {};
  limits.maxSevenZipWorkBytes = 1;
  rejects(
    [&] {
      inspectSevenZip(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "7z input work bypassed admission");
  limits = {};
  limits.maxIndexBytes = 1;
  rejects(
    [&] {
      inspectSevenZip(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "7z retained metadata bypassed admission");
  limits = {};
  limits.maxPages = 1;
  rejects(
    [&] {
      inspectSevenZip(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "7z entry limit bypassed");
  limits = {};
  limits.maxPageBytes = 1;
  rejects(
    [&] {
      readSevenZipPage(path, 0, index.members[0].name, index.members[0].bytes, limits, {});
    },
    ErrorCode::LIMIT_EXCEEDED, "7z output allocated before page admission");
  limits = {};
  limits.maxArchiveBytes = fs::file_size(path);
  check(inspectSevenZip(path, limits).members.size() == index.members.size(), "Exact 7z byte budget must fit");
  --limits.maxArchiveBytes;
  rejects(
    [&] {
      inspectSevenZip(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "7z archive limit bypassed");

  std::stop_source stop;

  stop.request_stop();
  rejects(
    [&] {
      inspectSevenZip(path, {}, stop.get_token());
    },
    ErrorCode::IO_ERROR, "7z indexing ignored cancellation");
  rejects(
    [&] {
      readSevenZipPage(path, 0, index.members[0].name, index.members[0].bytes, {}, stop.get_token());
    },
    ErrorCode::IO_ERROR, "7z page read ignored cancellation");
  rejects(
    [&] {
      readSevenZipPage(path, 0, "replaced.bmp", index.members[0].bytes, {}, {});
    },
    ErrorCode::INVALID_DOCUMENT, "7z replaced identity was accepted");
  rejects(
    [&] {
      readSevenZipPage(path, 0, index.members[0].name, index.members[0].bytes + 1, {}, {});
    },
    ErrorCode::INVALID_DOCUMENT, "7z replaced page size was accepted");
}

void rejectedData(const fs::path &root) {
  const auto path = root / "rejected.cb7";

  write(path, unhex(ENCRYPTED_HEADER));
  rejects(
    [&] {
      inspectSevenZip(path, {});
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Encrypted7z header was accepted");
  write(path, unhex(ENCRYPTED_DATA));

  rejects(
    [&] {
      const auto encrypted = inspectSevenZip(path, {});

      readSevenZipPage(path, 0, encrypted.members[0].name, encrypted.members[0].bytes, {}, {});
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Encrypted7z payload was accepted");
  write(path, unhex(PPMD));

  const auto ppmd = inspectSevenZip(path, {});

  rejects(
    [&] {
      readSevenZipPage(path, 0, ppmd.members[0].name, ppmd.members[0].bytes, {}, {});
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Unbudgeted7z PPMd was accepted");

  auto broken = unhex(COPY);

  broken[32] ^= 1;
  write(path, broken);

  const auto corrupt = inspectSevenZip(path, {});

  rejects(
    [&] {
      readSevenZipPage(path, 0, corrupt.members[0].name, corrupt.members[0].bytes, {}, {});
    },
    ErrorCode::INVALID_DOCUMENT, "7z stored page CRC corruption was accepted");
  broken = unhex(LZMA2_SOLID);
  broken[8] ^= 1;
  write(path, broken);
  rejects(
    [&] {
      inspectSevenZip(path, {});
    },
    ErrorCode::INVALID_DOCUMENT, "7z start header CRC was ignored");
  broken.resize(20);
  write(path, broken);
  rejects(
    [&] {
      inspectSevenZip(path, {});
    },
    ErrorCode::INVALID_DOCUMENT, "Truncated7z header was accepted");

  auto zero = unhex(ZERO_CRC);

  write(path, zero);

  const auto zeroIndex = inspectSevenZip(path, {});
  const auto good = readSevenZipPage(path, 0, "zero.bmp", 4, {}, {});

  check(good == unhex("9d0ad96d") && zeroIndex.members.size() == 1, "7z explicit zero CRC valid payload failed");
  zero[32] ^= 1;
  write(path, zero);
  rejects(
    [&] {
      readSevenZipPage(path, 0, "zero.bmp", 4, {}, {});
    },
    ErrorCode::INVALID_DOCUMENT, "7z explicit zero CRC was treated as absent");
}

void budgetOwnership() {
  check(readerSevenZipAllocate(1) == nullptr, "Unscoped7z allocation was admitted");

  SevenZipBudget budget(256, 128, {});
  auto *memory = readerSevenZipAllocate(32);

  check(memory && reinterpret_cast<std::uintptr_t>(memory) % alignof(std::max_align_t) == 0,
        "7z allocation alignment contract failed");

  auto *grown = readerSevenZipReallocate(memory, 64);

  check(grown, "7z budgeted reallocation failed");
  check(readerSevenZipReallocate(grown, 4096) == nullptr, "7z reallocation bypassed budget");
  readerSevenZipFree(grown);
  rejects(
    [&] {
      budget.check();
    },
    ErrorCode::LIMIT_EXCEEDED, "7z rejected allocation lost typed limit cause");
}
} // namespace

int main() {
  try {
    check(std::setlocale(LC_ALL, "C") != nullptr, "Cannot select test process C locale");
#ifndef _WIN32
    const auto callerLocale = uselocale(static_cast<locale_t>(nullptr));
#endif
    Fixtures fixture;

    roundTrip(fixture.root, COPY, "copy.cb7");
    roundTrip(fixture.root, LZMA_NOSOLID, "lzma.cb7");
    roundTrip(fixture.root, LZMA2_SOLID, "lzma2-solid.cb7");
    sourceIntegration(fixture.root);
    limits(fixture.root);
    rejectedData(fixture.root);
    budgetOwnership();

    check(std::string_view(std::setlocale(LC_ALL, nullptr)) == "C", "7z operations changed the process locale");
#ifndef _WIN32
    check(uselocale(static_cast<locale_t>(nullptr)) == callerLocale, "7z operation leaked its thread locale");
#endif

    std::cout << "7z independent cursors, solid codecs, Unicode, CRC, admission and cancellation passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
