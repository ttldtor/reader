// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0 AND BSD-2-Clause

#include "reader/comic.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <miniz.h>
#include <stdexcept>
#include <string>
#include <utility>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <winioctl.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace reader;
using Member = std::pair<std::string, std::string>;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-comic-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create private comic fixture directory");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root.parent_path() == fs::temp_directory_path() && root.filename().string().starts_with("reader-comic-tests-"))
      fs::remove_all(root, ignored);
  }

  fs::path root;
};

void write(const fs::path &path, std::string_view bytes) {
  fs::create_directories(path.parent_path());

  std::ofstream output(path, std::ios::binary | std::ios::trunc);

  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  check(static_cast<bool>(output), "Fixture write failed");
}

void write(const fs::path &path, const std::vector<std::uint8_t> &bytes) {
  write(path, std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
}

std::vector<std::uint8_t> archive(const std::vector<Member> &members) {
  mz_zip_archive zip{};

  check(mz_zip_writer_init_heap(&zip, 0, 0), "Cannot initialize fixture ZIP");

  std::vector<std::string> wireNames;

  for (const auto &[name, bytes] : members) {
    check(name.size() >= 3 && wireNames.size() < 26, "Fixture member name is too short");

    std::string wireName(name.size(), 'Z');

    wireName[0] = 'Q';
    wireName[1] = static_cast<char>('A' + wireNames.size());
    wireNames.push_back(wireName);

    if (!mz_zip_writer_add_mem(&zip, wireName.c_str(), bytes.data(), bytes.size(), MZ_NO_COMPRESSION)) {
      const auto reason = std::string(mz_zip_get_error_string(mz_zip_get_last_error(&zip)));

      mz_zip_writer_end(&zip);
      throw std::runtime_error("Cannot write fixture ZIP member " + name + ": " + reason);
    }
  }

  void *data{};
  std::size_t size{};

  check(mz_zip_writer_finalize_heap_archive(&zip, &data, &size), "Cannot finish fixture ZIP");

  const auto *begin = static_cast<const std::uint8_t *>(data);
  std::vector<std::uint8_t> result(begin, begin + size);

  mz_free(data);
  mz_zip_writer_end(&zip);

  // Patch equal-length member names to cover metadata the writer correctly refuses to create.
  for (std::size_t index = 0; index < wireNames.size(); ++index) {
    auto at = result.begin();

    for (;;) {
      at = std::search(at, result.end(), wireNames[index].begin(), wireNames[index].end());

      if (at == result.end())
        break;

      std::copy(members[index].first.begin(), members[index].first.end(), at);
      at += static_cast<std::ptrdiff_t>(wireNames[index].size());
    }
  }

  return result;
}

std::string bytes(const std::vector<std::uint8_t> &value) {
  return {reinterpret_cast<const char *>(value.data()), value.size()};
}

std::string utf8(const fs::path &path) {
  const auto value = path.generic_u8string();

  return {reinterpret_cast<const char *>(value.data()), value.size()};
}

void expectError(const auto &operation, ErrorCode expected, const char *message) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == expected, error.what());

    return;
  }

  throw std::runtime_error(message);
}

std::size_t signature(const std::vector<std::uint8_t> &data, std::string_view marker) {
  const auto found =
    std::search(data.begin(), data.end(), marker.begin(), marker.end(), [](std::uint8_t left, char right) {
      return left == static_cast<unsigned char>(right);
    });

  check(found != data.end(), "Fixture byte marker is missing");

  return static_cast<std::size_t>(found - data.begin());
}

void put32(std::vector<std::uint8_t> &data, std::size_t at, std::uint32_t value) {
  for (unsigned byte = 0; byte != 4; ++byte)
    data[at + byte] = static_cast<std::uint8_t>(value >> (byte * 8));
}

std::uint32_t get32(const std::vector<std::uint8_t> &data, std::size_t at) {
  std::uint32_t value{};

  for (unsigned byte = 0; byte != 4; ++byte)
    value |= static_cast<std::uint32_t>(data[at + byte]) << (byte * 8);

  return value;
}

void put16(std::vector<std::uint8_t> &data, std::size_t at, std::uint16_t value) {
  data[at] = static_cast<std::uint8_t>(value);
  data[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

void append32(std::vector<std::uint8_t> &data, std::uint32_t value) {
  const auto offset = data.size();

  data.resize(offset + 4);
  put32(data, offset, value);
}

void appendVint(std::vector<std::uint8_t> &data, std::uint64_t value) {
  do {
    const auto next = static_cast<std::uint8_t>(value & 127);

    value >>= 7;
    data.push_back(static_cast<std::uint8_t>(next | (value ? 128 : 0)));
  } while (value);
}

void rar4Header(std::vector<std::uint8_t> &output, std::vector<std::uint8_t> header) {
  put16(header, 5, static_cast<std::uint16_t>(header.size()));
  put16(header, 0, static_cast<std::uint16_t>(mz_crc32(0, header.data() + 2, header.size() - 2)));
  output.insert(output.end(), header.begin(), header.end());
}

std::vector<std::uint8_t> storedRar4(const std::vector<Member> &members, std::uint16_t fileFlags = 0,
                                     std::uint16_t mainFlags = 0, std::uint32_t attributes = 0x20,
                                     std::uint8_t host = 2, std::uint8_t method = 0x30) {
  std::vector<std::uint8_t> output{'R', 'a', 'r', '!', 0x1a, 7, 0};
  std::vector<std::uint8_t> main(13);

  main[2] = 0x73;
  put16(main, 3, mainFlags);
  rar4Header(output, std::move(main));

  for (const auto &[name, payload] : members) {
    std::vector<std::uint8_t> header(32 + name.size());

    header[2] = 0x74;
    put16(header, 3, static_cast<std::uint16_t>(0x8000 | fileFlags));
    put32(header, 7, static_cast<std::uint32_t>(payload.size()));
    put32(header, 11, static_cast<std::uint32_t>(payload.size()));
    header[15] = host;
    put32(
      header, 16,
      static_cast<std::uint32_t>(mz_crc32(0, reinterpret_cast<const unsigned char *>(payload.data()), payload.size())));
    header[24] = method == 0x30 ? 20 : 29;
    header[25] = method;
    put16(header, 26, static_cast<std::uint16_t>(name.size()));
    put32(header, 28, attributes);
    std::copy(name.begin(), name.end(), header.begin() + 32);
    rar4Header(output, std::move(header));
    output.insert(output.end(), payload.begin(), payload.end());
  }

  std::vector<std::uint8_t> end(7);

  end[2] = 0x7b;
  rar4Header(output, std::move(end));

  return output;
}

void rar5Header(std::vector<std::uint8_t> &output, std::uint64_t type, std::uint64_t flags,
                const std::vector<std::uint8_t> &fields) {
  std::vector<std::uint8_t> body;
  std::vector<std::uint8_t> wire;

  appendVint(body, type);
  appendVint(body, flags);
  body.insert(body.end(), fields.begin(), fields.end());
  appendVint(wire, body.size());
  wire.insert(wire.end(), body.begin(), body.end());
  append32(output, static_cast<std::uint32_t>(mz_crc32(0, wire.data(), wire.size())));
  output.insert(output.end(), wire.begin(), wire.end());
}

std::vector<std::uint8_t> storedRar5(const std::vector<Member> &members, std::uint64_t mainFlags = 0,
                                     std::uint64_t blockFlags = 2, std::uint64_t compression = 0,
                                     std::uint64_t attributes = 0x20, std::uint64_t host = 0,
                                     const std::vector<std::uint8_t> &extra = {}) {
  std::vector<std::uint8_t> output{'R', 'a', 'r', '!', 0x1a, 7, 1, 0};
  std::vector<std::uint8_t> main;

  appendVint(main, mainFlags);
  rar5Header(output, 1, 0, main);

  for (const auto &[name, payload] : members) {
    std::vector<std::uint8_t> fields;

    if (!extra.empty()) {
      appendVint(fields, extra.size());
    }

    appendVint(fields, payload.size());
    appendVint(fields, 4);
    appendVint(fields, payload.size());
    appendVint(fields, attributes);
    append32(fields, static_cast<std::uint32_t>(
                       mz_crc32(0, reinterpret_cast<const unsigned char *>(payload.data()), payload.size())));
    appendVint(fields, compression);
    appendVint(fields, host);
    appendVint(fields, name.size());
    fields.insert(fields.end(), name.begin(), name.end());
    fields.insert(fields.end(), extra.begin(), extra.end());
    rar5Header(output, 2, blockFlags | (!extra.empty() ? 1 : 0), fields);
    output.insert(output.end(), payload.begin(), payload.end());
  }

  rar5Header(output, 5, 0, {0});

  return output;
}

void rarBasics(const fs::path &root) {
  for (const bool rar5 : {false, true}) {
    const auto path = root / (rar5 ? "stored5.cbr" : "stored4.cbz");
    const std::vector<Member> members{
      {"10.jpg", "PAGE10"}, {"2.png", "PAGE2"}, {"nested/3.gif", "NESTED"}, {"note.txt", "NOTE"}};
    auto data = rar5 ? storedRar5(members) : storedRar4(members);

    write(path, data);

    const auto source = openComic(path);

    data.clear();
    data.shrink_to_fit();
    check(source->kind() == ComicKind::CBR && isComicPath(path), "RAR content detection failed");
    check(source->pages().size() == 3 && source->pages()[0].id == "2.png" && source->pages()[1].id == "10.jpg" &&
            source->pages()[2].id == "nested/3.gif",
          "RAR natural page index differs");
    check(bytes(source->readPage(0)) == "PAGE2" && bytes(source->readPage(2)) == "NESTED",
          "Stored RAR payload differs");
    check(source->fingerprint() == openComic(path)->fingerprint(), "RAR fingerprint changed without source changes");

    auto first = std::async(std::launch::async, [&] {
      return source->readPage(0);
    });
    auto second = std::async(std::launch::async, [&] {
      return source->readPage(2);
    });

    check(bytes(first.get()) == "PAGE2" && bytes(second.get()) == "NESTED", "RAR workers shared a decoder cursor");

    std::stop_source stopped;

    stopped.request_stop();
    expectError(
      [&] {
        (void)source->readPage(0, stopped.get_token());
      },
      ErrorCode::IO_ERROR, "Cancelled RAR page completed");
    expectError(
      [&] {
        (void)source->readPage(3);
      },
      ErrorCode::INVALID_DOCUMENT, "Out-of-range RAR page accepted");
    write(path, "changed archive");
    expectError(
      [&] {
        (void)source->readPage(0);
      },
      ErrorCode::IO_ERROR, "Changed RAR source was decoded");
  }

  const auto zip = root / "content-only.data";

  write(zip, archive({{"page.png", "ZIP PAGE"}}));
  check(isComicPath(zip) && openComic(zip)->kind() == ComicKind::CBZ, "ZIP comic required a comic extension");
  write(zip, storedRar5({{"page.png", "RAR PAGE"}}));
  check(isComicPath(zip) && openComic(zip)->kind() == ComicKind::CBR, "RAR comic required a comic extension");

  const auto book = root / "strong-book.cbz";

  write(book, archive({{"book.fb2", "<FictionBook/>"}, {"page.png", "IMAGE"}}));
  check(!isComicPath(book), "Strong book markers lost to a misleading comic extension");
  expectError(
    [&] {
      (void)openComic(book);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Book package was opened as a comic");
}

void rarRejections(const fs::path &root) {
  const auto path = root / "rejected.cbr";

  for (const bool rar5 : {false, true}) {
    for (const auto *name : {"../bad.png", "/bad.png", "C:bad.png", "a//b.png", "a/../b.png", "dot./b.png"}) {
      const std::vector<Member> members{{name, "PAGE"}};

      write(path, rar5 ? storedRar5(members) : storedRar4(members));
      expectError(
        [&] {
          (void)openComic(path);
        },
        ErrorCode::INVALID_DOCUMENT, "Unsafe RAR member path accepted");
    }

    for (const auto &members :
         {std::vector<Member>{{"same.png", "A"}, {"same.png", "B"}},
          std::vector<Member>{{"A.png", "A"}, {"a.png", "B"}}, std::vector<Member>{{"a/b.png", "A"}, {"a\\b.png", "B"}},
          std::vector<Member>{{std::string("bad\0.png", 8), "PAGE"}}}) {
      write(path, rar5 ? storedRar5(members) : storedRar4(members));
      expectError(
        [&] {
          (void)openComic(path);
        },
        ErrorCode::INVALID_DOCUMENT, "Ambiguous RAR member accepted");
    }

    auto corrupt =
      rar5 ? storedRar5({{"page.png", "ORIGINAL_PAYLOAD"}}) : storedRar4({{"page.png", "ORIGINAL_PAYLOAD"}});
    const auto payload = signature(corrupt, "ORIGINAL_PAYLOAD");

    corrupt[payload] ^= 1;
    write(path, corrupt);

    const auto source = openComic(path);

    expectError(
      [&] {
        (void)source->readPage(0);
      },
      ErrorCode::INVALID_DOCUMENT,
      rar5 ? "Corrupt RAR5 payload escaped decoder CRC" : "Corrupt RAR4 payload escaped decoder CRC");
    corrupt.resize(corrupt.size() / 2);
    write(path, corrupt);
    expectError(
      [&] {
        (void)openComic(path);
      },
      ErrorCode::INVALID_DOCUMENT, "Truncated RAR ranges accepted");
  }

  for (const auto flags : {1U, 2U, 4U, 16U}) {
    write(path, storedRar4({{"page.png", "PAGE"}}, static_cast<std::uint16_t>(flags)));
    expectError(
      [&] {
        (void)openComic(path);
      },
      ErrorCode::UNSUPPORTED_FORMAT, "RAR4 split/encrypted/solid member accepted");
  }

  write(path, storedRar4({{"page.png", "PAGE"}}, 0, 8));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "RAR4 solid archive accepted");
  write(path, storedRar4({{"page.png", "PAGE"}}, 0, 0, 0120777, 3));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "RAR4 symlink accepted");
  write(path, storedRar4({{"page.png", "PAGE"}}, 0, 0, 0x400));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "RAR4 reparse member accepted");

  for (const auto flags : {1U, 3U}) {
    write(path, storedRar5({{"page.png", "PAGE"}}, flags));
    expectError(
      [&] {
        (void)openComic(path);
      },
      ErrorCode::UNSUPPORTED_FORMAT, "RAR5 volume accepted");
  }

  write(path, storedRar5({{"page.png", "PAGE"}}, 0, 2 | 8));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "RAR5 split member accepted");
  write(path, storedRar5({{"page.png", "PAGE"}}, 0, 2, 0, 0120777, 1));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "RAR5 symlink accepted");
  write(path, storedRar5({{"page.png", "PAGE"}}, 0, 2, 0, 0x400));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "RAR5 reparse member accepted");
  write(path, storedRar5({{"page.png", "PAGE"}}, 0, 2, 0, 0x20, 0, {1, 1}));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "RAR5 encrypted extra accepted");
  write(path, storedRar5({{"page.png", "PAGE"}}, 0, 2, 0, 0x20, 0, {1, 5}));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "RAR5 redirection extra accepted");
  const std::string zeroCrcPayload("\x9d\x0a\xd9\x6d", 4);
  auto zeroCrc = storedRar5({{"page.png", zeroCrcPayload}});

  write(path, zeroCrc);
  check(bytes(openComic(path)->readPage(0)) == zeroCrcPayload, "Explicit zero-valued RAR5 CRC was not valid");
  zeroCrc[signature(zeroCrc, zeroCrcPayload)] ^= 1;
  write(path, zeroCrc);

  const auto zeroCrcSource = openComic(path);

  expectError(
    [&] {
      (void)zeroCrcSource->readPage(0);
    },
    ErrorCode::INVALID_DOCUMENT, "Explicit zero-valued RAR5 CRC was treated as absent");

  write(path, "not an archive");
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::INVALID_DOCUMENT, "Invalid comic-extension fallback accepted");
}

void rarBounds(const fs::path &root) {
  const auto path = root / "bounded.cbr";

  for (const bool rar5 : {false, true}) {
    const auto data = rar5 ? storedRar5({{"a.png", "ABCDE"}}) : storedRar4({{"a.png", "ABCDE"}});
    ComicLimits limits;

    write(path, data);
    limits.maxPageBytes = 5;
    limits.maxArchiveBytes = data.size();
    check(bytes(openComic(path, limits)->readPage(0)) == "ABCDE", "Exact RAR page/archive byte admission failed");
    limits.maxPageBytes = 4;
    expectError(
      [&] {
        (void)openComic(path, limits);
      },
      ErrorCode::LIMIT_EXCEEDED, "RAR page cap ignored");
    limits = {};
    limits.maxArchiveBytes = data.size() - 1;
    expectError(
      [&] {
        (void)openComic(path, limits);
      },
      ErrorCode::LIMIT_EXCEEDED, "RAR archive byte cap ignored");
    limits = {};
    limits.maxIndexBytes = 32;
    expectError(
      [&] {
        (void)openComic(path, limits);
      },
      ErrorCode::LIMIT_EXCEEDED, "RAR metadata cap ignored");
    limits = {};
    limits.maxRarHeaderBytes = 6;
    expectError(
      [&] {
        (void)openComic(path, limits);
      },
      ErrorCode::LIMIT_EXCEEDED, "RAR header cap ignored");
    limits = {};
    limits.maxPages = 1;
    write(path, rar5 ? storedRar5({{"a.png", "A"}, {"b.png", "B"}}) : storedRar4({{"a.png", "A"}, {"b.png", "B"}}));
    expectError(
      [&] {
        (void)openComic(path, limits);
      },
      ErrorCode::LIMIT_EXCEEDED, "RAR entry cap ignored");
  }

  ComicLimits limits;

  // Admission precedes package detection, even when strong book markers would
  // otherwise reject this path as a non-comic format.
  write(path, archive({{"book.fb2", "<FictionBook/>"}, {"page.png", "IMAGE"}}));
  limits.maxArchiveBytes = 1;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Comic archive file admission happened after package probing");
  limits = {};
  limits.maxRarDictionaryBytes = 256 * 1024 * 1024 - 1;
  write(path, storedRar4({{"page.png", "not a compressed stream"}}, 0, 0, 0x20, 2, 0x33));
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "RAR4 conservative dictionary admission ignored");
  write(path, storedRar5({{"page.png", "not a compressed stream"}}, 0, 2, (1ULL << 7) | (9ULL << 10)));
  for (unsigned exponent = 7; exponent <= 9; ++exponent) {
    const auto dictionary = (128ULL * 1024) << exponent;

    write(path, storedRar5({{"page.png", "header admission only"}}, 0, 2,
                           (1ULL << 7) | (static_cast<std::uint64_t>(exponent) << 10)));
    limits.maxRarDictionaryBytes = static_cast<std::size_t>(dictionary);
    check(openComic(path, limits)->pages().size() == 1, "RAR5 exact 16/32/64 MiB dictionary admission failed");
    --limits.maxRarDictionaryBytes;
    expectError(
      [&] {
        (void)openComic(path, limits);
      },
      ErrorCode::LIMIT_EXCEEDED, "RAR5 one-short dictionary cap accepted");
  }

  write(path, storedRar5({{"page.png", "unsupported dictionary"}}, 0, 2, (1ULL << 7) | (10ULL << 10)));
  limits = {};
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "RAR5 unsupported 128 MiB window accepted");
  write(path, storedRar5({{"page.png", "not a compressed stream"}}, 0, 2, (1ULL << 7) | (9ULL << 10)));
  limits.maxRarDictionaryBytes = 64 * 1024 * 1024 - 1;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "RAR5 declared dictionary admission ignored");
}

// Embedded fixture data below retains its upstream BSD-2-Clause notice.
/*-
 * Copyright (c) 2018 Grzegorz Antoniak
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR(S) ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR(S) BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
// libarchive 3.8.11 libarchive/test/test_read_format_rar5_multiple_files_solid.rar.uu.
// Decoded original SHA256: 0aa2c652c06304dedd93019663c1d52d5e85055d5fdb8045bfcc4345b90b4a0f.
// Only .bin suffixes become .png and their header CRCs are updated; compressed payloads are unchanged.
// Modified fixture SHA256: 8514bb5805c2950649a402ebe747996bad5998125e44283d72ca2b36f64dd1b7.
std::vector<std::uint8_t> compressedSolidRar5() {
  constexpr std::string_view HEX =
    "526172211a07010009efc86f0b0105070406010180808000114892982702030bf902048020a48302c6b2137e801d0109"
    "74657374312e706e670a0313675fac5b1a5a9e10c9e775011865546526f48057f5f3e7cf924924924924924924924924"
    "924924924924924924924924924924924924924924924924924924924924924924bfcf399c35ad9757bed45d3ca939d5"
    "cb3b7c7b9eeb7d1acccebc3cfc774db7bd9be9dff18cd679e6b0ceacce9cfc1dc000800801b0c37f3f1efeeedecebeae"
    "9e8e7e6e5e4e3e2e1e0dfdedddcdbdad9d8d7d6d5d4d3d2d1d0cfcecdcccbcac9c8c7c6c5c4c3c2c1c0bfbebdbcbbbab"
    "9b8b7b6b5b4b3b2b1b0afaeadacabaaa9a8a7a6a5a4a3a2a1a09f9e9d9c9b9a999897969594939291908f8e8d8c8b8a8"
    "98887868584838281807f7e7d7c7b7a7978ffffbfbfcfdfbd98f60a670a65af57ca288d7f24216d7016dc580c4d1a2d9"
    "425913280e6d831831366c888969085b5c05f98b0189a345b284b226501cfc83183136f24444b4842dae02fc4580c4d1"
    "a2d9425913280e7e018c189b7822225a4216d7017de2c06268d16ca12c8994069875e15f98eb95f7dc5abe9b7aaf98be"
    "a73d794e5ee29c8daf8ac5fe0033b7e4f62702030b9900048020a48302cbaf66f1c01d010974657374322e706e670a03"
    "137a5fac5b2d547317410d1670002002006a5fc7f7b9e0c5ea7f30ebc3bf8fe5fe009e50cae02702030baa00048020a4"
    "8302d923b19fc01d010974657374332e706e670a03137e5fac5bd03d0003403d2770002002006dd7f1fdf30fef4d0f2b"
    "281f4863b821f4863b821f4863b821ee61d7877f1fcbfc0085bc550b2702030b9900048020a48302d43ec410c01d0109"
    "74657374342e706e670a0313815fac5ba1261d12420e1670002002006d97f1fdecf062f63f9875e1dfc7f2ff001d7756"
    "5103050400";
  std::vector<std::uint8_t> result;

  result.reserve(HEX.size() / 2);

  const auto digit = [](char ch) {
    return ch <= '9' ? ch - '0' : ch - 'a' + 10;
  };

  for (std::size_t at = 0; at < HEX.size(); at += 2) {
    result.push_back(static_cast<std::uint8_t>(digit(HEX[at]) * 16 + digit(HEX[at + 1])));
  }

  return result;
}

void solidRar5(const fs::path &root) {
  const auto path = root / "solid.cbr";
  const auto fixture = compressedSolidRar5();

  write(path, fixture);

  const auto source = openComic(path);

  check(source->pages().size() == 4, "Compressed solid RAR5 index lost pages");

  for (std::size_t page = 0; page < source->pages().size(); ++page) {
    const auto decoded = source->readPage(page);

    check(decoded.size() == 4096, "Solid RAR5 page length differs");

    // The producer fixture stores independent little-endian quadratic sequences.
    for (std::size_t word = 0; word < decoded.size() / 4; ++word) {
      const auto k = static_cast<int>(word + 1);
      const auto expected = static_cast<std::uint32_t>(std::max(0, k * (k - 3) + static_cast<int>(page) + 2));

      check(get32(decoded, word * 4) == expected, "Solid RAR5 dictionary continuity produced incorrect page bytes");
    }
  }

  auto late = std::async(std::launch::async, [&] {
    return source->readPage(3);
  });
  auto early = std::async(std::launch::async, [&] {
    return source->readPage(0);
  });

  check(late.get().size() == 4096 && early.get().size() == 4096, "Solid RAR5 concurrent cursors interfered");

  ComicLimits limits;

  limits.maxRarWorkBytes = 1000;

  const auto metadataOnly = openComic(path, limits);

  check(metadataOnly->pages().size() == 4, "Solid RAR5 indexing decompressed page data");
  expectError(
    [&] {
      (void)metadataOnly->readPage(3);
    },
    ErrorCode::LIMIT_EXCEEDED, "Solid predecessor work escaped admission");

  limits.maxRarWorkBytes = 6000;

  const auto bounded = openComic(path, limits);

  check(bounded->readPage(0).size() == 4096, "Bounded solid work rejected the first page");
  expectError(
    [&] {
      (void)bounded->readPage(3);
    },
    ErrorCode::LIMIT_EXCEEDED, "Solid predecessor decoding was omitted from the work budget");

  std::uintmax_t low{};
  std::uintmax_t high = 1024 * 1024;

  while (low + 1 < high) {
    const auto middle = low + (high - low) / 2;

    limits.maxRarWorkBytes = middle;

    try {
      (void)openComic(path, limits)->readPage(3);
      high = middle;
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::LIMIT_EXCEEDED, error.what());
      low = middle;
    }
  }

  limits.maxRarWorkBytes = high;
  check(openComic(path, limits)->readPage(3).size() == 4096, "Exact solid RAR5 work boundary failed");
  --limits.maxRarWorkBytes;
  expectError(
    [&] {
      (void)openComic(path, limits)->readPage(3);
    },
    ErrorCode::LIMIT_EXCEEDED, "One-short solid work bound accepted");
}

void archiveBasics(const fs::path &root) {
  const auto path = root / fs::path(u8"комикс.cbz");
  const auto unicode = utf8(fs::path(u8"страница2.PNG"));

  write(path, archive({{"10.JPG", "PAGE10"},
                       {"2.png", "PAGE2"},
                       {"02.png", "PAGE02"},
                       {"chapter10/1.bmp", "CHAPTER10"},
                       {"chapter2/10.gif", "CHAPTER2"},
                       {unicode, "UNICODE"},
                       {"notes.txt", "not a page"}}));

  const auto source = openComic(path);
  const auto pages = source->pages();

  check(source->kind() == ComicKind::CBZ && isComicPath(path), "CBZ detection failed");
  check(source->sourcePath() == fs::canonical(path) && !source->title().empty(), "Source metadata missing");
  check(pages.size() == 6, "Only supported raster suffixes should be indexed");
  check(pages[0].id == "2.png" && pages[1].id == "02.png" && pages[2].id == "10.JPG" &&
          pages[3].id == "chapter2/10.gif" && pages[4].id == "chapter10/1.bmp" && pages[5].id == unicode,
        "Natural ordering, nesting or UTF-8 identity was lost");
  check(pages[0].encodedBytes == 5 && bytes(source->readPage(0)) == "PAGE2", "CBZ payload differs");
  check(bytes(source->readPage(5)) == "UNICODE", "Unicode ZIP member payload differs");
  check(source->fingerprint() == openComic(path)->fingerprint(), "Unchanged index fingerprint differs");

  auto first = std::async(std::launch::async, [&] {
    return source->readPage(0);
  });

  auto second = std::async(std::launch::async, [&] {
    return source->readPage(4);
  });

  check(bytes(first.get()) == "PAGE2" && bytes(second.get()) == "CHAPTER10",
        "Concurrent page reads shared mutable archive state");
  expectError(
    [&] {
      (void)source->readPage(pages.size());
    },
    ErrorCode::INVALID_DOCUMENT, "Out-of-range comic index accepted");

  std::stop_source stopped;

  stopped.request_stop();
  expectError(
    [&] {
      (void)source->readPage(0, stopped.get_token());
    },
    ErrorCode::IO_ERROR, "Cancelled page read completed");

  write(path, "replacement archive");
  expectError(
    [&] {
      (void)source->readPage(0);
    },
    ErrorCode::IO_ERROR, "Changed archive was read using stale metadata");
}

void invalidArchives(const fs::path &root) {
  const auto path = root / "bad.cbz";

  for (const auto *name : {"../outside.png", "/absolute.png", "nested/../outside.png", "drive:c.png", "empty//name.png",
                           "dot./name.png"}) {
    write(path, archive({{name, "PAGE"}}));
    expectError(
      [&] {
        (void)openComic(path);
      },
      ErrorCode::INVALID_DOCUMENT, "Unsafe member path accepted");
  }

  for (const auto &members :
       {std::vector<Member>{{"A.png", "A"}, {"a.png", "B"}}, std::vector<Member>{{"a/b.png", "A"}, {"a\\b.png", "B"}},
        std::vector<Member>{{"same.png", "A"}, {"same.png", "B"}}}) {
    write(path, archive(members));
    expectError(
      [&] {
        (void)openComic(path);
      },
      ErrorCode::INVALID_DOCUMENT, "Ambiguous member names accepted");
  }

  write(path, archive({{std::string("\xc0\xaf") + ".png", "PAGE"}}));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::INVALID_DOCUMENT, "Invalid UTF-8 member accepted");
  write(path, archive({{"notes.txt", "No raster pages"}}));
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::INVALID_DOCUMENT, "Page-less ZIP accepted");
  write(path, "not a ZIP");
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::INVALID_DOCUMENT, "Malformed ZIP accepted");

  auto encrypted = archive({{"page.png", "PAGE"}});
  const auto central = signature(encrypted, std::string_view("PK\1\2", 4));
  const auto local = signature(encrypted, std::string_view("PK\3\4", 4));

  encrypted[central + 8] |= 1;
  encrypted[local + 6] |= 1;
  write(path, encrypted);
  expectError(
    [&] {
      (void)openComic(path);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Encrypted comic page accepted");

  auto corrupt = archive({{"page.png", "UNIQUE_PAGE_PAYLOAD"}});
  const auto payload = signature(corrupt, "UNIQUE_PAGE_PAYLOAD");

  corrupt[payload] ^= 1;
  write(path, corrupt);

  const auto crcSource = openComic(path);

  expectError(
    [&] {
      (void)crcSource->readPage(0);
    },
    ErrorCode::INVALID_DOCUMENT, "Corrupt comic payload escaped CRC verification");
}

void bounds(const fs::path &root) {
  const auto path = root / "bounds.cbz";

  write(path, archive({{"a.png", "PAGE_A"}, {"b.jpg", "PAGE_B"}}));

  ComicLimits limits;

  limits.maxPages = 1;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Entry cap ignored");
  limits = {};
  limits.maxPageBytes = 3;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Page byte cap ignored");
  limits = {};
  limits.maxIndexBytes = 64;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Miniz metadata allocation exceeded its cap");
  limits = {};
  limits.maxArchiveBytes = 3;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Archive cap ignored");
  limits = {};
  limits.maxPages = 0;
  expectError(
    [&] {
      (void)openComic(path, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Zero bounds accepted");
}

void folderBasics(const fs::path &root) {
  const auto folder = root / fs::path(u8"папка");

  write(folder / "10.png", "TEN");
  write(folder / "2.png", "TWO");
  write(folder / "nested" / "1.bmp", "NESTED");
  write(folder / "notes.txt", "Ignored");

  const auto source = openComic(folder);

  check(source->kind() == ComicKind::DIRECTORY && isComicPath(folder), "Folder detection failed");
  check(source->pages().size() == 3 && source->pages()[0].id == "2.png" && source->pages()[2].id == "nested/1.bmp",
        "Folder index order failed");
  check(bytes(source->readPage(1)) == "TEN", "Folder payload differs");
  check(!isComicPath(root / "book.epub"), "Ordinary book was classified as a comic");

  const auto fingerprint = source->fingerprint();

  write(folder / "1.png", "NEW_PAGE");
  check(openComic(folder)->fingerprint() != fingerprint, "Changed folder manifest kept its fingerprint");
  write(folder / "2.png", "CHANGED_PAGE_LENGTH");
  expectError(
    [&] {
      (void)source->readPage(0);
    },
    ErrorCode::IO_ERROR, "Changed folder page accepted");

  ComicLimits limits;

  limits.maxPages = 1;
  expectError(
    [&] {
      (void)openComic(folder, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Folder entry cap ignored");
  limits = {};
  limits.maxIndexBytes = 64;
  expectError(
    [&] {
      (void)openComic(folder, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Folder metadata cap ignored");

  const auto links = root / "links";

  fs::create_directory(links);

  std::error_code error;

  fs::create_directory_symlink(folder, links / "redirect", error);

  if (!error) {
    expectError(
      [&] {
        (void)openComic(links);
      },
      ErrorCode::INVALID_DOCUMENT, "Folder symlink was followed");
    expectError(
      [&] {
        (void)openComic(links / "redirect");
      },
      ErrorCode::INVALID_DOCUMENT, "Root folder symlink was followed");
  } else {
    std::cout << "SKIP symbolic-link fixture: " << error.message() << '\n';
  }
}

void folderPathBudget(const fs::path &root) {
  const auto folder = root / std::string(150, 'd');

  write(folder / "a.png", "A");
  write(folder / "b.png", "B");

  ComicLimits limits;

  limits.maxIndexBytes = 1200;
  expectError(
    [&] {
      (void)openComic(folder, limits);
    },
    ErrorCode::LIMIT_EXCEEDED, "Full native page paths escaped the folder metadata budget");
}

void sparseArchive(const fs::path &root) {
  constexpr std::uint32_t PREFIX_BYTES = 128 * 1024 * 1024;

  const auto path = root / "sparse.cbz";
  auto data = archive({{"page.png", "SPARSE_PAGE"}});
  const auto central = signature(data, std::string_view("PK\1\2", 4));
  const auto end = signature(data, std::string_view("PK\5\6", 4));

  put32(data, central + 42, get32(data, central + 42) + PREFIX_BYTES);
  put32(data, end + 16, get32(data, end + 16) + PREFIX_BYTES);

  std::ofstream output(path, std::ios::binary);

  check(static_cast<bool>(output), "Cannot create sparse fixture");
#ifdef _WIN32
  const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

  check(handle != INVALID_HANDLE_VALUE, "Cannot open owned sparse fixture handle");

  DWORD returned{};

  const auto marked = DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);

  CloseHandle(handle);

  if (!marked) {
    output.close();
    fs::remove(path);
    std::cout << "SKIP sparse fixture: filesystem does not allow sparse marking\n";

    return;
  }
#endif
  output.seekp(PREFIX_BYTES);
  output.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
  output.close();

  ComicLimits limits;

  limits.maxIndexBytes = 64 * 1024;

  const auto source = openComic(path, limits);

  check(fs::file_size(path) > PREFIX_BYTES && source->pages().size() == 1 &&
          bytes(source->readPage(0)) == "SPARSE_PAGE",
        "Large archive did not support bounded file-backed page reading");
}
} // namespace

int main() {
  try {
    Fixtures fixture;

    archiveBasics(fixture.root);
    rarBasics(fixture.root);
    rarRejections(fixture.root);
    rarBounds(fixture.root);
    solidRar5(fixture.root);
    invalidArchives(fixture.root);
    bounds(fixture.root);
    folderBasics(fixture.root);
    folderPathBudget(fixture.root);
    sparseArchive(fixture.root);

    std::cout << "Comic source ordering, payloads, concurrency, bounds, malformed inputs and folders passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
