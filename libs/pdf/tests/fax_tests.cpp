// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/fax.hpp"
#include "content_fixtures.hpp"
#include <iostream>

namespace {
using namespace reader_pdf;
using namespace reader_pdf::detail;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

template <class F> void rejects(F action, ErrorCode code) {
  try {
    action();
  } catch (const Error &error) {
    check(error.code() == code, "Wrong Fax error category");
    return;
  }
  throw std::runtime_error("Expected Fax error");
}

std::vector<std::uint8_t> bits(std::string_view input) {
  std::vector<std::uint8_t> out((input.size() + 7) / 8);
  for (std::size_t n = 0; n < input.size(); ++n) {
    out[n / 8] |= static_cast<std::uint8_t>((input[n] == '1') << (7 - n % 8));
  }
  return out;
}

std::vector<std::uint8_t> decode(std::string_view code, std::size_t width, std::size_t height,
                                 FaxOptions options = {}) {
  Budget budget{Limits{}, {}};
  return decodeFax(bits(code), width, height, options, budget);
}

constexpr std::string_view END = "000000000001000000000001";

void examples() {
  check(decode("11" + std::string(END), 8, 2) == std::vector<std::uint8_t>(16, 255), "White vertical rows");
  // Horizontal white 0 + black 8, then identical reference line using V(0).
  const auto black = decode("0010011010100010111" + std::string(END), 8, 2);
  check(black == std::vector<std::uint8_t>(16, 0), "All-black horizontal and reference line");
  // White 4 black 4, then V(-1), V(0), then V(+1), V(0).
  const auto moved = decode(std::string("001") + "1011" + "011" + "0101" + "0111" + std::string(END), 8, 3);
  const std::vector<std::uint8_t> expected{255, 255, 255, 255, 0,   0,   0,   0,   255, 255, 255, 0,
                                           0,   0,   0,   0,   255, 255, 255, 255, 0,   0,   0,   0};
  check(moved == expected, "Signed vertical transitions");

  FaxOptions raw;
  raw.endOfBlock = false;
  raw.blackIs1 = true;
  check(decode("00100110101000101", 8, 1, raw) == std::vector<std::uint8_t>(8, 255), "JBIG2 MMR without marker");

  FaxOptions mh;
  mh.k = 0;
  mh.endOfBlock = false;
  check(decode("1011011", 8, 1, mh) == std::vector<std::uint8_t>({255, 255, 255, 255, 0, 0, 0, 0}),
        "One-dimensional row");
  mh.endOfLine = true;
  check(decode("0000000000011011011", 8, 1, mh)[7] == 0, "One-dimensional EOL");

  FaxOptions mixed;
  mixed.k = 2;
  mixed.endOfBlock = false;
  const auto data =
    decode(std::string("000000000001") + "1" + "1011" + "011" + "000000000001" + "0" + "11", 8, 2, mixed);
  check(std::equal(data.begin(), data.begin() + 8, data.begin() + 8), "Mixed one- and two-dimensional rows");

  // A black island in the reference line is skipped by pass mode.
  const auto passed = decode(std::string("001") + "1011" + "011" + "1" + "0001" + "1" + std::string(END), 12, 2);
  check(std::all_of(passed.begin() + 12, passed.end(),
                    [](auto v) {
                      return v == 255;
                    }),
        "Pass mode");

  FaxOptions align;
  align.byteAlign = true;
  align.endOfBlock = false;
  check(decode("100000001", 8, 2, align) == std::vector<std::uint8_t>(16, 255), "Byte-aligned rows");
}

void extendedExamples() {
  FaxOptions raw;
  raw.endOfBlock = false;
  const auto shifted =
    decode(std::string("001") + "1110" + "0010" + "0000010" + "1" + "000011" + "1" + "0000011" + "1" + "000010" + "1",
           12, 5, raw);
  const unsigned boundaries[] = {6, 3, 5, 8, 6};
  for (std::size_t row = 0; row < 5; ++row) {
    for (std::size_t x = 0; x < 12; ++x) {
      check(shifted[row * 12 + x] == (x < boundaries[row] ? 255 : 0), "Vertical offsets two or three");
    }
  }

  FaxOptions mh;
  mh.k = 0;
  mh.endOfBlock = false;
  check(decode("0000000111110011011101011001", 3000, 1, mh) == std::vector<std::uint8_t>(3000, 255),
        "White extended makeup codes");
  check(decode("00110101000000011111000000110100000000101000", 3000, 1, mh) == std::vector<std::uint8_t>(3000, 0),
        "Black extended makeup codes");

  mh.endOfBlock = true;
  const auto rtc = std::string("000000000001");
  const auto terminated = decode("1011011" + rtc + rtc + rtc + rtc + rtc + rtc, 8, 1, mh);
  check(terminated[0] == 255 && terminated[7] == 0, "Group 3 return-to-control marker");
}

void limits() {
  FaxOptions raw;
  raw.endOfBlock = false;
  rejects(
    [&] {
      (void)decode("", 8, 1, raw);
    },
    ErrorCode::INVALID);
  rejects(
    [&] {
      (void)decode("00110011011", 8, 1, raw);
    },
    ErrorCode::INVALID);
  rejects(
    [&] {
      (void)decode("0000001", 8, 1, raw);
    },
    ErrorCode::UNSUPPORTED);
  rejects(
    [&] {
      (void)decode("1", 8, 2, raw);
    },
    ErrorCode::INVALID);
  std::stop_source stop;
  stop.request_stop();
  Budget cancelledBudget{Limits{}, stop.get_token()};
  rejects(
    [&] {
      (void)decodeFax(bits("1"), 8, 1, raw, cancelledBudget);
    },
    ErrorCode::CANCELLED);
  Limits low;
  low.maxWorkUnits = 1;
  Budget bounded{low, {}};
  rejects(
    [&] {
      (void)decodeFax(bits("1"), 8, 1, raw, bounded);
    },
    ErrorCode::LIMIT);
}

void integration() {
  using namespace reader_pdf::test;
  const auto encoded = bits("0011011011" + std::string(END));
  const std::string body(reinterpret_cast<const char *>(encoded.data()), encoded.size());
  const auto pdf =
    classic({"<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 8 1] >>",
             "<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /XObject << /I 5 0 R >> >> >>",
             streamBytes("8 0 0 1 0 0 cm /I Do"),
             streamBytes(body, "/Type /XObject /Subtype /Image /Width 8 /Height 1 /BitsPerComponent 1 "
                               "/ColorSpace /DeviceGray /Filter /CCITTFaxDecode /DecodeParms << /K -1 /Columns 8 >>")});
  auto document = Document::open({pdf.begin(), pdf.end()});
  unsigned admitted{};
  auto image = document.renderPage(0, 8, 1, {}, [&](std::size_t size) {
    check(size == 24, "Fax admission count");
    ++admitted;
  });
  check(admitted == 1 && image.pixels[0] == 255 && image.pixels[23] == 0, "Standalone Fax rendering");
  const auto stencil =
    classic({"<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 8 1] >>",
             "<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /XObject << /I 5 0 R >> >> >>",
             streamBytes("0 0 1 rg 8 0 0 1 0 0 cm /I Do"),
             streamBytes(body, "/Type /XObject /Subtype /Image /Width 8 /Height 1 /ImageMask true "
                               "/Filter /CCITTFaxDecode /DecodeParms << /K -1 /Columns 8 >>")});
  auto maskDocument = Document::open({stencil.begin(), stencil.end()});
  const auto blue = maskDocument.renderPage(0, 8, 1);
  check(blue.pixels[0] == 255 && blue.pixels[21] == 0 && blue.pixels[22] == 0 && blue.pixels[23] == 255,
        "Fax stencil uses its current fill color");

  // A malformed code is deferred until the output callback has admitted pixels.
  const auto invalid =
    classic({"<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 8 1] >>",
             "<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /XObject << /I 5 0 R >> >> >>",
             streamBytes("8 0 0 1 0 0 cm /I Do"),
             streamBytes(std::string(1, char(0)),
                         "/Type /XObject /Subtype /Image /Width 8 /Height 1 /BitsPerComponent 1 "
                         "/ColorSpace /DeviceGray /Filter /CCITTFaxDecode /DecodeParms << /K -1 /Columns 8 >>")});
  const auto badDocument = Document::open({invalid.begin(), invalid.end()});

  struct Rejected {};

  try {
    (void)badDocument.renderPage(0, 8, 1, {}, [](std::size_t) {
      throw Rejected{};
    });
    check(false, "Fax admission exception was lost");
  } catch (const Rejected &) {
  }
  rejects(
    [&] {
      (void)badDocument.renderPage(0, 8, 1);
    },
    ErrorCode::INVALID);
  Limits basic;
  basic.basicStructureOnly = true;
  rejects(
    [&] {
      (void)Document::open({pdf.begin(), pdf.end()}, basic);
    },
    ErrorCode::UNSUPPORTED);
}
} // namespace

int main() {
  try {
    examples();
    extendedExamples();
    limits();
    integration();
    std::cout << "Fax coding, bounds and integration passed\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
