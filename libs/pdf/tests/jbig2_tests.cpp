// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/jbig2.hpp"
#include "../src/jbig2_arithmetic.hpp"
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
      byte = (byte << 1) | decoder.bit(context);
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
    append(region, 0, 1);
    append(region, 255, 1);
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

int main() {
  try {
    arithmetic();
    generic();
    return 0;
  } catch (std::exception const &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
