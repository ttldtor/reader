// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "text_detection.hpp"

#include <algorithm>
#include <array>
#include <compact_enc_det/compact_enc_det.h>
#include <limits>

namespace reader::formats {
namespace {
constexpr std::size_t MIN_UNICODE_UNITS = 8;
constexpr double MIN_UNICODE_LANE_RATIO = 0.75;
constexpr double MIN_UNICODE_LANE_MARGIN = 0.30;
constexpr double MIN_UTF32_ZERO_RATIO = 0.95;

void validate(const TextDetectionOptions &options) {
  if (!options.maxSampleBytes || options.maxSampleBytes > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
      !options.minNonAsciiBytes) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid text detection bounds");
  }
}

bool control(std::uint8_t value) {
  return value < 0x20 && value != '\t' && value != '\n' && value != '\r' && value != '\f';
}

double laneScore(std::span<const std::uint8_t> sample, std::size_t lane, std::size_t stride, bool zeroOnly) {
  std::size_t count{}, total{};

  for (std::size_t index = lane; index < sample.size(); index += stride) {
    const auto value = sample[index];
    const bool highByte = value == 0 || value == 3 || value == 4 || value == 5 || value == 6 || value == 9 ||
                          value == 0x0e || value == 0x30;
    count += zeroOnly ? value == 0 : highByte;
    ++total;
  }

  return total ? static_cast<double>(count) / static_cast<double>(total) : 0;
}

bool validUtf32Sample(std::span<const std::uint8_t> sample, bool little) {
  for (std::size_t index = 0; index + 3 < sample.size(); index += 4) {
    const auto *p = sample.data() + index;
    const auto scalar =
      little
        ? std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24)
        : std::uint32_t(p[3]) | (std::uint32_t(p[2]) << 8) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[0]) << 24);

    if (!scalar || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff))
      return false;
  }

  return true;
}
} // namespace

std::optional<TextEncoding> detectUnicodeTextEncoding(std::span<const std::uint8_t> bytes,
                                                      const TextDetectionOptions &options) {
  validate(options);
  const auto sample = bytes.first(std::min(bytes.size(), options.maxSampleBytes));

  if (sample.size() < MIN_UNICODE_UNITS * 2 || !std::ranges::any_of(sample, control))
    return {};

  if (bytes.size() % 4 == 0 && sample.size() >= MIN_UNICODE_UNITS * 4) {
    const auto little = (laneScore(sample, 2, 4, true) + laneScore(sample, 3, 4, true)) / 2;
    const auto big = (laneScore(sample, 0, 4, true) + laneScore(sample, 1, 4, true)) / 2;

    if (little >= MIN_UTF32_ZERO_RATIO && little - big >= MIN_UNICODE_LANE_MARGIN && validUtf32Sample(sample, true))
      return TextEncoding::UTF32_LE;
    if (big >= MIN_UTF32_ZERO_RATIO && big - little >= MIN_UNICODE_LANE_MARGIN && validUtf32Sample(sample, false))
      return TextEncoding::UTF32_BE;
  }

  if (bytes.size() % 2 == 0) {
    const auto little = laneScore(sample, 1, 2, false);
    const auto big = laneScore(sample, 0, 2, false);

    if (little >= MIN_UNICODE_LANE_RATIO && little - big >= MIN_UNICODE_LANE_MARGIN)
      return TextEncoding::UTF16_LE;
    if (big >= MIN_UNICODE_LANE_RATIO && big - little >= MIN_UNICODE_LANE_MARGIN)
      return TextEncoding::UTF16_BE;
  }

  return {};
}

TextEncodingGuess guessLegacyTextEncoding(std::span<const std::uint8_t> bytes, const TextDetectionOptions &options) {
  validate(options);
  auto length = std::min(bytes.size(), options.maxSampleBytes);
  std::size_t start{};
  // Skip a bounded ASCII preface without joining unrelated byte windows or
  // cutting a multibyte stream at arbitrary middle/tail offsets.
  const auto search = bytes.first(std::min(bytes.size(), options.maxSampleBytes));
  const auto high = std::ranges::find_if(search, [](std::uint8_t value) {
    return value >= 0x80;
  });

  if (high == search.end())
    return {};

  const auto highOffset = static_cast<std::size_t>(high - search.begin());

  if (highOffset > length / 2) {
    start = highOffset / 2;
    length = std::min(bytes.size() - start, options.maxSampleBytes);
  }

  const auto sample = bytes.subspan(start, length);
  const auto evidence = static_cast<std::size_t>(std::ranges::count_if(sample, [](std::uint8_t value) {
    return value >= 0x80;
  }));
  bool reliable{};
  int consumed{};
  const auto found = CompactEncDet::DetectEncoding(
    reinterpret_cast<const char *>(sample.data()), static_cast<int>(sample.size()), nullptr, nullptr, nullptr,
    UNKNOWN_ENCODING, UNKNOWN_LANGUAGE, CompactEncDet::QUERY_CORPUS, true, &consumed, &reliable);

  if (found == UNKNOWN_ENCODING || found == BINARYENC || found == ASCII_7BIT || found == UTF8UTF8)
    return {{}, false, static_cast<std::size_t>(std::max(consumed, 0))};

  auto encoding = parseTextEncoding(MimeEncodingName(found));

  if (encoding == TextEncoding::AUTO || encoding == TextEncoding::STRICT_AUTO)
    encoding.reset();

  return {encoding, reliable && evidence >= options.minNonAsciiBytes, static_cast<std::size_t>(std::max(consumed, 0))};
}
} // namespace reader::formats
