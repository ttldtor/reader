// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <reader/position.hpp>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;

void require(bool accepted, const char *message) {
  if (!accepted) {
    throw std::runtime_error(message);
  }
}

class Fixture {
public:
  Fixture()
      : root(
          fs::temp_directory_path() /
          ("reader-position-decimal-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    require(fs::create_directory(root), "Cannot own fresh position fixture directory");
  }

  ~Fixture() {
    // Only this newly created directory and its original files are ever written.
    std::error_code ignored;

    fs::remove_all(root, ignored);
  }

  fs::path root;
};

void write(const fs::path &path, const std::string &text) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);

  output << text;
  output.close();
  require(static_cast<bool>(output), "Cannot write owned fixture");
}

std::string read(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);

  require(static_cast<bool>(input), "Cannot read owned fixture");

  return {std::istreambuf_iterator<char>(input), {}};
}

void checkPositions() {
  Fixture fixture;
  const auto book = fixture.root / "original.fb2";
  reader::PositionStore store(fixture.root / "state");

  write(book, "Original local numeric-position fixture.");

  const std::array fractions{
    0.0, -0.0, 0.125, 0.625, std::numeric_limits<double>::denorm_min(), std::nextafter(1.0, 0.0), 1.0};
  reader::ReadingPosition position;

  position.anchor.block = 7;

  for (const double value : fractions) {
    position.anchor.fraction = value;
    store.save(book, position);

    const auto loaded = store.load(book);

    require(loaded && loaded->anchor.block == 7, "Position identity/integer fields changed");
    require(std::bit_cast<std::uint64_t>(loaded->anchor.fraction) == std::bit_cast<std::uint64_t>(value),
            "Decimal fraction did not survive an exact save/load roundtrip");
  }

  position.anchor.fraction = 0.125;
  store.save(book, position);

  const auto file = fs::directory_iterator(store.directory())->path();
  const auto saved = read(file);
  const std::string prefix = "fraction=\"";
  const auto begin = saved.find(prefix);

  require(begin != std::string::npos, "Fraction attribute missing");

  const auto first = begin + prefix.size();
  const auto last = saved.find('"', first);

  require(last != std::string::npos, "Fraction attribute unterminated");

  for (const auto invalid :
       {"", "+0.125", " 0.125", "0.125tail", "0,125", "nan", "inf", "-0.1", "1.1", "1e-9999", "1e9999"}) {
    auto malformed = saved;

    malformed.replace(first, last - first, invalid);
    write(file, malformed);
    require(!store.load(book), "Malformed or unbounded decimal position accepted");
    require(read(file) == malformed, "Readonly position load rewrote stored data");
  }

  write(file, saved);
  const auto restored = store.load(book);

  require(restored && restored->anchor.fraction == 0.125, "Valid saved state did not recover");
  require(read(book) == "Original local numeric-position fixture.", "Book fixture changed");
}
} // namespace

int main() {
  try {
    checkPositions();
    std::cout << "Decimal position roundtrip and rejection contracts passed.\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
