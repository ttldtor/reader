// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/jbig2.hpp"
#include "../src/jbig2_arithmetic.hpp"
#include "../src/jbig2_huffman.hpp"
#include <iostream>

using namespace reader_pdf;
using namespace reader_pdf::detail;

void check(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}

std::vector<std::uint8_t> hex(std::string_view input) {
  std::vector<std::uint8_t> out;
  for (std::size_t n = 0; n < input.size(); n += 2) {
    unsigned v{};
    auto [p, e] = std::from_chars(input.data() + n, input.data() + n + 2, v, 16);
    check(e == std::errc{} && p == input.data() + n + 2, "hex");
    out.push_back(static_cast<std::uint8_t>(v));
  }
  return out;
}

void arithmetic() {
  // Published decoder conformance sequence from ITU-T T.88 Annex H.2.
  auto encoded = hex("84c73bfce1a1430402200000410dbb86f4317fff88ff37471adb6adfffac");
  auto expected = hex("00020051000000c00352872aaaaaaaaa82c02000fcd79ef6bf7fed904f46a3bf");
  Budget budget;
  reader_pdf::detail::jbig2::Arithmetic decoder(encoded, budget);
  std::uint8_t context{};
  std::vector<std::uint8_t> actual;
  for (unsigned n = 0; n < 32; ++n) {
    unsigned byte{};
    for (unsigned b = 0; b < 8; ++b)
      byte = (byte << 1) | unsigned(decoder.bit(context));
    actual.push_back(static_cast<std::uint8_t>(byte));
  }
  check(actual == expected, "Arithmetic conformance sequence differs");
}

void append(std::vector<std::uint8_t> &out, std::uint32_t value, unsigned n) {
  while (n) {
    --n;
    out.push_back(static_cast<std::uint8_t>(value >> (n * 8)));
  }
}

void add(std::vector<std::uint8_t> &out, unsigned id, unsigned type, std::span<const std::uint8_t> data) {
  append(out, id, 4);
  append(out, type, 1);
  append(out, 0, 1);
  append(out, 1, 1);
  append(out, static_cast<std::uint32_t>(data.size()), 4);
  out.insert(out.end(), data.begin(), data.end());
}

std::vector<std::uint8_t> sample(unsigned pattern) {
  std::vector<std::uint8_t> bytes, page, region;
  for (unsigned n : {3, 3, 0, 0})
    append(page, n, 4);
  append(page, 0x44, 1);
  append(page, 0, 2);
  add(bytes, 1, 48, page);
  for (unsigned n : {1, 1, 1, 1})
    append(region, n, 4);
  append(region, 4, 1);
  append(region, pattern << 1, 1);
  const unsigned count = pattern == 0 ? 4 : 1;
  for (unsigned n = 0; n < count; ++n) {
    constexpr int dx[] = {3, -3, 2, -2};
    constexpr int dy[] = {-1, -1, -2, -2};
    append(region, static_cast<std::uint8_t>(pattern == 0 ? dx[n] : pattern == 1 ? 3 : 2), 1);
    append(region, static_cast<std::uint8_t>(pattern == 0 ? dy[n] : -1), 1);
  }
  auto data = hex("84c7ffac");
  region.insert(region.end(), data.begin(), data.end());
  add(bytes, 2, 38, region);
  return bytes;
}

void generic() {
  for (unsigned pattern = 0; pattern < 4; ++pattern) {
    auto data = sample(pattern);
    Budget budget;
    const auto pixels = decodeJbig2(data, {}, 3, 3, budget);
    check(pixels.size() == 9 && std::count(pixels.begin(), pixels.end(), 255) == 1 && pixels[4] == 255,
          "Generic region or placement");
    Budget next;
    check(decodeJbig2(data, {}, 3, 3, next) == pixels, "Repeat decode changed its output");
    try {
      Budget wrong;
      (void)decodeJbig2(data, {}, 2, 3, wrong);
      check(false, "Dimensions accepted");
    } catch (Error const &e) {
      check(e.code() == ErrorCode::INVALID, "Dimension category");
    }
    try {
      Budget low;
      low.limits.maxDecodedBytes = 8;
      (void)decodeJbig2(data, {}, 3, 3, low);
      check(false, "Sample bound ignored");
    } catch (Error const &e) {
      check(e.code() == ErrorCode::LIMIT, "Sample limit category");
    }
    try {
      std::stop_source stop;
      stop.request_stop();
      Budget cancelledBudget{{}, stop.get_token()};
      (void)decodeJbig2(data, {}, 3, 3, cancelledBudget);
      check(false, "Cancellation ignored");
    } catch (Error const &e) {
      check(e.code() == ErrorCode::CANCELLED, "Cancellation category");
    }
    data.pop_back();
    try {
      Budget wrong;
      (void)decodeJbig2(data, {}, 3, 3, wrong);
      check(false, "Truncated segment accepted");
    } catch (Error const &e) {
      check(e.code() == ErrorCode::INVALID, "Truncated category");
    }
  }
}

std::vector<std::uint8_t> packedBits(std::string bits) {
  while (bits.size() % 8)
    bits += '0';
  std::vector<std::uint8_t> out(bits.size() / 8);
  for (std::size_t n = 0; n < bits.size(); ++n)
    out[n / 8] |= static_cast<std::uint8_t>((bits[n] == '1') << (7 - n % 8));
  return out;
}

void appendSegment(std::vector<std::uint8_t> &out, unsigned id, unsigned type, std::span<const std::uint8_t> data,
                   std::initializer_list<unsigned> refs = {}, unsigned page = 1) {
  append(out, id, 4);
  append(out, type, 1);
  append(out, static_cast<std::uint32_t>(refs.size() << 5), 1);
  for (const auto ref : refs)
    append(out, ref, 1);
  append(out, page, 1);
  append(out, static_cast<std::uint32_t>(data.size()), 4);
  out.insert(out.end(), data.begin(), data.end());
}

std::vector<std::uint8_t> symbolDictionary() {
  std::vector<std::uint8_t> data;
  append(data, 1, 2);
  append(data, 1, 4);
  append(data, 1, 4);
  // One 8x2 symbol, raw collective rows, then export the single symbol.
  auto code = packedBits("10"
                         "1110101"
                         "111111"
                         "00000");
  data.insert(data.end(), code.begin(), code.end());
  data.push_back(0xaa);
  data.push_back(0x55);
  code = packedBits("00000"
                    "00001");
  data.insert(data.end(), code.begin(), code.end());
  return data;
}

void huffmanSymbols() {
  auto symbols = symbolDictionary();
  std::vector<std::uint8_t> globals;
  appendSegment(globals, 0, 0, symbols, {}, 0);
  for (const bool transposed : {false, true}) {
    std::vector<std::uint8_t> data, page, text;
    for (unsigned n : {10, 4, 0, 0})
      append(page, n, 4);
    append(page, 64, 1);
    append(page, 0, 2);
    appendSegment(data, 1, 48, page);
    for (unsigned n : {10, 4, 0, 0})
      append(text, n, 4);
    append(text, 0, 1);
    append(text, transposed ? 81 : 17, 2);
    append(text, 0, 2);
    append(text, 1, 4);
    std::string lengths;
    for (unsigned n = 0; n < 35; ++n)
      lengths += n == 1 ? "0001" : "0000";
    // Code length 1 for the one symbol, then start the text data on a byte boundary.
    auto codes = packedBits(lengths + "0");
    text.insert(text.end(), codes.begin(), codes.end());
    codes = packedBits("0"
                       "100"
                       "000000001"
                       "0"
                       "01");
    text.insert(text.end(), codes.begin(), codes.end());
    appendSegment(data, 2, 6, text, {0});
    Budget budget;
    const auto out = decodeJbig2(data, globals, 10, 4, budget);
    for (unsigned y = 0; y < 4; ++y)
      for (unsigned x = 0; x < 10; ++x) {
        const auto expected = (y >= 1 && y < 3 && x >= 1 && x < 9 && ((x + y) % 2 == 0)) ? 0 : 255;
        check(out[y * 10 + x] == expected, "Huffman symbol, global import or transposed placement");
      }
    try {
      Budget wrong;
      (void)decodeJbig2(data, {}, 10, 4, wrong);
      check(false, "Missing symbol import accepted");
    } catch (Error const &e) {
      check(e.code() == ErrorCode::INVALID, "Missing import category");
    }
  }
}

void genericMmr() {
  std::vector<std::uint8_t> data, page, region;
  for (unsigned n : {3, 3, 0, 0})
    append(page, n, 4);
  append(page, 0x44, 1);
  append(page, 0, 2);
  add(data, 1, 48, page);
  for (unsigned n : {2, 2, 1, 1})
    append(region, n, 4);
  append(region, 4, 1);
  append(region, 1, 1);
  // Two all-white rows use the vertical-zero code on the initial white row.
  region.push_back(0xc0);
  add(data, 2, 39, region);
  Budget budget;
  const auto pixels = decodeJbig2(data, {}, 3, 3, budget);
  check(pixels == std::vector<std::uint8_t>{0, 0, 0, 0, 255, 255, 0, 255, 255}, "MMR generic region polarity");
}

void importLimit() {
  std::vector<std::uint8_t> globals, definition;
  append(definition, 1, 2);
  append(definition, 4, 4);
  append(definition, 4, 4);
  // Four one-pixel symbols in a raw collective row.
  auto code = packedBits("0"
                         "10"
                         "0"
                         "0"
                         "0"
                         "111111"
                         "00000");
  definition.insert(definition.end(), code.begin(), code.end());
  definition.push_back(0xa0);
  code = packedBits("00000"
                    "00100");
  definition.insert(definition.end(), code.begin(), code.end());
  appendSegment(globals, 0, 0, definition, {}, 0);
  definition.clear();
  append(definition, 1, 2);
  append(definition, 4, 4);
  append(definition, 0, 4);
  definition.insert(definition.end(), code.begin(), code.end());
  appendSegment(globals, 1, 0, definition, {0}, 0);
  appendSegment(globals, 2, 0, definition, {0}, 0);
  std::vector<std::uint8_t> data, page, text;
  for (unsigned n : {10, 4, 0, 0})
    append(page, n, 4);
  append(page, 64, 1);
  append(page, 0, 2);
  appendSegment(data, 3, 48, page);
  for (unsigned n : {10, 4, 0, 0})
    append(text, n, 4);
  append(text, 0, 1);
  append(text, 17, 2);
  append(text, 0, 2);
  append(text, 1, 4);
  appendSegment(data, 4, 6, text, {0, 1, 2});
  Budget budget;
  budget.limits.maxObjects = 10;
  try {
    (void)decodeJbig2(data, globals, 10, 4, budget);
    check(false, "Cumulative symbol imports exceeded their limit");
  } catch (Error const &error) {
    check(error.code() == ErrorCode::LIMIT, "Cumulative symbol imports must fail before reading text codes");
  }
}

void largeSymbolTable() {
  using namespace reader_pdf::detail::jbig2;
  std::vector<HuffmanRow> rows;
  for (unsigned n = 0; n < 1024; ++n)
    rows.push_back({10, 0, n, 0});
  Budget budget;
  budget.limits.maxWorkUnits = 100000;
  Huffman table(rows, budget);
  std::string input;
  for (unsigned n = 0; n < 32; ++n) {
    const auto value = n * 31;
    for (int bit = 9; bit >= 0; --bit)
      input += ((value >> bit) & 1) ? '1' : '0';
  }
  const auto bytes = packedBits(input);
  Bits bits(bytes, budget);
  for (unsigned n = 0; n < 32; ++n)
    check(table.value(bits) == n * 31, "Large symbol table lookup");
}

int main() {
  try {
    arithmetic();
    generic();
    huffmanSymbols();
    genericMmr();
    importLimit();
    largeSymbolTable();
    return 0;
  } catch (std::exception const &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
