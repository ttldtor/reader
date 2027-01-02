// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <array>
#include <iomanip>
#include <sstream>
#include <string>

namespace reader_pdf::test {
inline std::string layeredPdf() {
  const auto decimal = [](std::size_t n) {
    std::ostringstream s;
    s << std::setfill('0') << std::setw(10) << n;
    return s.str();
  };
  const auto row = [](unsigned type, std::size_t offset, unsigned generation) {
    std::string s(7, '\\0');
    s[0] = char(type);
    for (unsigned i = 0; i < 4; ++i) {
      s[4 - i] = char(offset & 255);
      offset >>= 8;
    }
    s[5] = char(generation >> 8);
    s[6] = char(generation);
    return s;
  };
  const auto stream = [](const std::string &fields, const std::string &data) {
    return "<< " + fields + " /Length " + std::to_string(data.size()) + " >>\nstream\n" + data + "\nendstream";
  };

  std::string source = "%PDF-1.7\n";
  const auto linearized = source.size();
  source += "7 0 obj\n<< /Linearized 1 /L 0000000000 /O 3 /N 1 >>\nendobj\n";
  const auto early = source.size();
  source += "6 0 obj\n";
  const auto dataAt = source.size();
  source += stream("/Type /XRef /Size 9 /Root 1 0 R /Prev 0000000000 /Index [4 4] /W [1 4 2]", std::string(28, '\\0'));
  source += "\nendobj\n";
  std::array<std::size_t, 4> offsets{};
  const std::array<std::string, 4> objects{
    "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << >> /Contents 4 0 R >>",
    stream("", "0 0 1 rg 0 0 72 72 re f")};
  for (std::size_t i = 0; i < objects.size(); ++i) {
    offsets[i] = source.size();
    source += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const auto late = source.size();
  std::string tail = row(0, 0, 65535);
  for (std::size_t i = 0; i < 3; ++i) {
    tail += row(1, offsets[i], 0);
  }
  tail += row(1, late, 0);
  source += "8 0 obj\n" + stream("/Type /XRef /Size 9 /Root 1 0 R /Index [0 4 8 1] /W [1 4 2]", tail) +
            "\nendobj\nstartxref\n" + std::to_string(early) + "\n%%EOF\n";
  const auto payload = source.find("stream\n", dataAt) + 7;
  source.replace(payload, 28, row(1, offsets[3], 0) + row(0, 0, 0) + row(1, early, 0) + row(1, linearized, 0));
  source.replace(source.find("/L ") + 3, 10, decimal(source.size()));
  source.replace(source.find("/Prev ") + 6, 10, decimal(late));
  return source;
}
} // namespace reader_pdf::test
