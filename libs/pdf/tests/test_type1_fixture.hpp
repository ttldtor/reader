// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace reader_pdf::test {
using Type1Bytes = std::vector<std::uint8_t>;

inline Type1Bytes type1Encode(const Type1Bytes &source, std::uint16_t initial, unsigned prefix) {
  Type1Bytes result;
  std::uint16_t state = initial;

  for (std::size_t i = 0; i < source.size() + prefix; ++i) {
    const auto plain = i < prefix ? std::uint8_t(0) : source[i - prefix];
    const auto encoded = std::uint8_t(plain ^ (state >> 8));
    state = static_cast<std::uint16_t>((std::uint32_t(encoded) + state) * 52845u + 22719u);
    result.push_back(encoded);
  }

  return result;
}

inline void type1Number(Type1Bytes &bytes, int value) {
  if (value >= -107 && value <= 107) {
    bytes.push_back(std::uint8_t(value + 139));
  } else {
    bytes.push_back(255);

    for (int shift : {24, 16, 8, 0}) {
      bytes.push_back(std::uint8_t(std::uint32_t(value) >> shift));
    }
  }
}

inline Type1Bytes type1Command(std::initializer_list<int> values, unsigned op) {
  Type1Bytes result;

  for (const auto v : values) {
    type1Number(result, v);
  }

  if (op >= 1200) {
    result.push_back(12);
    op -= 1200;
  }

  result.push_back(std::uint8_t(op));

  return result;
}

inline void type1Append(Type1Bytes &to, const Type1Bytes &from) {
  to.insert(to.end(), from.begin(), from.end());
}

inline Type1Bytes type1Box() {
  auto bytes = type1Command({50, 600}, 13);
  type1Append(bytes, type1Command({0, 0}, 21));
  type1Append(bytes, type1Command({200, 0}, 5));
  type1Append(bytes, type1Command({0, 700}, 5));
  type1Append(bytes, type1Command({-200, 0}, 5));
  type1Append(bytes, type1Command({}, 9));
  type1Append(bytes, type1Command({}, 14));

  return bytes;
}

struct Type1Fixture {
  Type1Bytes bytes;
  std::size_t clear{}, encrypted{};
};

inline Type1Fixture makeType1Fixture(std::map<std::string, Type1Bytes> glyphs = {{"A", type1Box()}},
                                     std::vector<Type1Bytes> subrs = {}, int prefix = 4, bool hex = false,
                                     std::string encoding = "StandardEncoding",
                                     std::string matrix = "[.001 0 0 .001 0 0]", unsigned capacityExtra = 0) {
  const std::string header = "%!PS-AdobeFont-1.0: OriginalFixture 1.0\n"
                             "/FontType 1 def\n/PaintType 0 def\n/FontMatrix " +
                             matrix +
                             " def\n"
                             "/Encoding " +
                             encoding + " def\ncurrentfile eexec\n";
  std::string privateText = "/Private 8 dict dup begin\n/lenIV " + std::to_string(prefix) + " def\n/Subrs " +
                            std::to_string(subrs.size()) + " array\n";

  const auto blob = [&](const Type1Bytes &program) {
    const auto encoded = prefix < 0 ? program : type1Encode(program, 4330, static_cast<unsigned>(prefix));

    return std::to_string(encoded.size()) + " RD " + std::string(encoded.begin(), encoded.end());
  };

  for (std::size_t i = 0; i < subrs.size(); ++i) {
    privateText += "dup " + std::to_string(i) + " " + blob(subrs[i]) + " NP\n";
  }

  privateText += "ND\n/CharStrings " + std::to_string(glyphs.size() + capacityExtra) + " dict dup begin\n";

  for (const auto &[name, bytes] : glyphs) {
    privateText += "/" + name + " " + blob(bytes) + " ND\n";
  }

  privateText += "end\nend\n";
  auto encrypted = type1Encode(Type1Bytes(privateText.begin(), privateText.end()), 55665, 4);

  if (hex) {
    Type1Bytes hexadecimal;
    constexpr char DIGITS[] = "0123456789abcdef";

    for (const auto byte : encrypted) {
      hexadecimal.push_back(DIGITS[byte >> 4]);
      hexadecimal.push_back(DIGITS[byte & 15]);
    }

    encrypted = std::move(hexadecimal);
  }

  Type1Fixture result{{header.begin(), header.end()}, header.size(), encrypted.size()};
  type1Append(result.bytes, encrypted);

  return result;
}
} // namespace reader_pdf::test
