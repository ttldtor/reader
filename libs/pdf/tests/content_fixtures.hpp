// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace reader_pdf::test {
inline std::string streamBytes(const std::string &bytes, const std::string &fields = {}) {
  return "<< " + fields + " /Length " + std::to_string(bytes.size()) + " >>\nstream\n" + bytes + "\nendstream";
}

inline std::string classic(const std::vector<std::string> &objects) {
  std::string data = "%PDF-1.7\n";
  std::ostringstream xref;
  xref << "xref\n0 " << objects.size() + 1 << "\n0000000000 65535 f \n";
  for (std::size_t i = 0; i < objects.size(); ++i) {
    xref << std::setw(10) << std::setfill('0') << data.size() << " 00000 n \n";
    data += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  return data + xref.str() + "trailer\n<< /Size " + std::to_string(objects.size() + 1) +
         " /Root 1 0 R >>\nstartxref\n" + std::to_string(data.size()) + "\n%%EOF\n";
}

// One packed page, a separate content stream and an xref stream with its
// own entry. The optional encoder writes real zlib bytes in Reader tests.
template <class Encode> std::string packed(Encode encode, bool flate) {
  std::string data = "%PDF-1.7\n";
  std::string table;
  const auto entry = [&](unsigned type, std::size_t field, unsigned slot) {
    table += static_cast<char>(type);
    for (int shift : {24, 16, 8, 0})
      table += static_cast<char>((field >> shift) & 255);
    table += static_cast<char>(slot >> 8);
    table += static_cast<char>(slot & 255);
  };
  const auto object = [&](unsigned id, const std::string &body) {
    entry(1, data.size(), 0);
    data += std::to_string(id) + " 0 obj\n" + body + "\nendobj\n";
  };
  const std::string filter = flate ? " /Filter /FlateDecode" : "";
  entry(0, 0, 65535);
  object(1, "<< /Type /Catalog /Pages 2 0 R >>");
  object(2, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
  entry(2, 5, 0);
  object(4, streamBytes(encode("0 1 0 rg 0 0 50 40 re f\n"), filter));
  object(
    5, streamBytes(encode("3 0 << /Type /Page /Parent 2 0 R /MediaBox [0 0 50 40] /Resources << >> /Contents 4 0 R >>"),
                   "/Type /ObjStm /N 1 /First 4" + filter));
  const auto offset = data.size();
  entry(1, offset, 0);
  if (flate) {
    std::string rows;
    for (std::size_t i = 0; i < table.size(); ++i) {
      if (i % 7 == 0)
        rows += static_cast<char>(2);
      rows += static_cast<char>(static_cast<unsigned char>(table[i]) -
                                (i < 7 ? 0 : static_cast<unsigned char>(table[i - 7])));
    }
    table = std::move(rows);
  }
  data += "6 0 obj\n" +
          streamBytes(encode(table), "/Type /XRef /Size 7 /Root 1 0 R /W [1 4 2] /Index [0 7]" + filter +
                                       (flate ? " /DecodeParms << /Columns 7 /Predictor 12 >>" : "")) +
          "\nendobj\nstartxref\n" + std::to_string(offset) + "\n%%EOF\n";
  return data;
}

inline std::string mixed() {
  const std::string first = "q 0 0 1 rg 0 0 120 90 re f Q\nq 1 0 0 1 5 5 cm\n";
  return classic(
    {"<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] /MediaBox [0 0 120 90] >>",
     "<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Block 6 0 R /Photo 7 0 R >> >> /Contents 9 0 R "
     ">>",
     "<< /Length 8 0 R >>\nstream\n" + first + "endstream",
     streamBytes("/Block Do Q q 40 0 0 30 55 5 cm /Photo Do Q\n1 1 0 rg 65 15 10 10 re f"),
     streamBytes("1 0 0 rg -10 -10 80 80 re f",
                 "/Type /XObject /Subtype /Form /BBox [0 0 40 30] /Matrix [1 0 0 1 5 0] /Resources << >>"),
     streamBytes(std::string("\x00\xff\x00", 3),
                 "/Type /XObject /Subtype /Image /ColorSpace /DeviceRGB /Width 1 /Height 1 /BitsPerComponent 8"),
     std::to_string(first.size()), "[4 0 R 5 0 R]"});
}
} // namespace reader_pdf::test
