// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

// Bounded deterministic mutation smoke through the public parser entry point.
// CTest passes the original fixture directory; no network or GUI is involved.
#include <mobi/book.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;

void parseCandidate(const Bytes &bytes) {
  mobi::Limits limits;

  limits.maxInputBytes = 128 * 1024;
  limits.maxExpandedBytes = 2 * 1024 * 1024;
  limits.maxMetadataBytes = 256 * 1024;
  limits.maxWorkUnits = 2 * 1024 * 1024;
  limits.maxIndexEntries = 10000;
  limits.maxRecursionDepth = 16;

  try {
    const auto book = mobi::parse(bytes, limits);
    std::size_t retained{};

    for (const auto &section : book.sections) {
      retained += section.html.size();
    }

    for (const auto &resource : book.resources) {
      retained += resource.bytes.size();
    }

    if (retained > limits.maxExpandedBytes) {
      throw std::runtime_error("Parser result escaped its expanded-content bound");
    }
  } catch (const mobi::Error &) {
    // Mutations may become valid data or a typed invalid/unsupported/limit result.
  }
}
} // namespace

int main(int argc, char **argv) {
  try {
    if (argc != 2) {
      throw std::runtime_error("CTest must pass the original fixture directory");
    }

    const std::filesystem::path fixtures(argv[1]);
    std::mt19937 random(0x4D4F4249);
    std::size_t cases{};

    for (const auto *name : {"format-original.mobi", "format-palmdoc.mobi", "independent-kf8.azw3"}) {
      std::ifstream input(fixtures / name, std::ios::binary);

      if (!input) {
        throw std::runtime_error("Original mutation seed is missing");
      }

      const Bytes seed{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};

      for (std::size_t length = 0; length < std::min<std::size_t>(seed.size(), 320); ++length) {
        parseCandidate(Bytes(seed.begin(), seed.begin() + length));
        ++cases;
      }

      for (std::size_t trial = 0; trial < 768; ++trial) {
        auto bytes = seed;
        const auto offset = static_cast<std::size_t>(random()) % bytes.size();

        bytes[offset] ^= static_cast<std::uint8_t>(1U << (random() % 8));
        parseCandidate(bytes);
        ++cases;
      }
    }

    for (std::size_t trial = 0; trial < 256; ++trial) {
      Bytes bytes(static_cast<std::size_t>(random()) % 256);

      for (auto &byte : bytes) {
        byte = static_cast<std::uint8_t>(random());
      }

      parseCandidate(bytes);
      ++cases;
    }

    std::cout << cases << " bounded mutation cases completed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
