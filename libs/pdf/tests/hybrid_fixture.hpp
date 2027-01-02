// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include <array>
#include <iomanip>
#include <sstream>
#include <string>

namespace reader_pdf::test {
// Build a hybrid section whose stream replaces a free table row with a packed
// page. The supplemental stream itself has no entry in either index.
inline std::string hybridPdf(bool linearized = false, bool updated = false) {
  const auto decimal = [](std::size_t n) {
    std::ostringstream result;
    result << std::setfill('0') << std::setw(10) << n;

    return result.str();
  };
  const auto stream = [](const std::string &fields, const std::string &bytes) {
    return "<< " + fields + " /Length " + std::to_string(bytes.size()) + " >>\nstream\n" + bytes + "\nendstream";
  };

  std::string source = "%PDF-1.7\n";
  std::array<std::size_t, 10> offsets{};
  const auto size = linearized ? 10 : 8;
  if (linearized) {
    offsets[9] = source.size();
    source += "9 0 obj\n<< /Linearized 1 /L 0000000000 /O 3 /N 1 >>\nendobj\n";
  }

  const auto tableSize = linearized ? 8 * 20 + 12 : 7 * 20 + 8;
  std::size_t table{}, rows{};
  if (linearized) {
    table = source.size();
    source += "xref\n";
    rows = source.size();
    source += std::string(tableSize, ' ');
    source += "trailer\n<< /Size 10 /Root 1 0 R /XRefStm 0000000000 /Prev 0000000000 >>\n"
              "startxref\n0\n%%EOF\n";
  }

  const auto object = [&](unsigned id, const std::string &data) {
    offsets[id] = source.size();
    source += std::to_string(id) + " 0 obj\n" + data + "\nendobj\n";
  };
  object(1, "<< /Type /Catalog /Pages 2 0 R >>");
  object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 20 20] >>");
  object(4, "null");
  const std::string page = "<< /Type /Page /Parent 2 0 R /Contents 7 0 R >>";
  object(5, stream("/Type /ObjStm /N 1 /First 4", "3 0 " + page));
  object(7, stream("", "0 0 1 rg 0 0 20 20 re f"));

  const std::string packed{char(2), char(0), char(0), char(0), char(5), char(0), char(0)};
  object(6, stream("/Type /XRef /Size " + std::to_string(size) + " /W [1 4 2] /Index [3 1]", packed));
  if (!linearized) {
    table = source.size();
    source += "xref\n";
    rows = source.size();
    source += std::string(tableSize, ' ');
    source += "trailer\n<< /Size 8 /Root 1 0 R /XRefStm " + decimal(offsets[6]) + " >>\nstartxref\n" +
              std::to_string(table) + "\n%%EOF\n";
  } else {
    const auto main = source.size();
    source += "xref\n0 1\n0000000000 65535 f \ntrailer\n<< /Size 10 /Root 1 0 R >>\nstartxref\n" +
              std::to_string(table) + "\n%%EOF\n";
    source.replace(source.find("/Prev ") + 6, 10, decimal(main));
    source.replace(source.find("/XRefStm ") + 9, 10, decimal(offsets[6]));
    source.replace(source.find("/L ") + 3, 10, decimal(source.size()));
  }

  std::string directory = "0 6\n0000000000 65535 f \n";
  for (unsigned id = 1; id < 6; ++id) {
    directory += offsets[id] ? decimal(offsets[id]) + " 00000 n \n" : "0000000000 00000 f \n";
  }
  directory += "7 1\n" + decimal(offsets[7]) + " 00000 n \n";
  if (linearized) {
    directory += "9 1\n" + decimal(offsets[9]) + " 00000 n \n";
  }
  source.replace(rows, tableSize, directory);

  if (updated) {
    const auto pageOffset = source.size();
    source += "3 0 obj\n<< /Type /Page /Parent 2 0 R /Contents 8 0 R >>\nendobj\n";
    const auto contentOffset = source.size();
    source += "8 0 obj\n" + stream("", "1 0 0 rg 0 0 20 20 re f") + "\nendobj\n";
    const auto next = source.size();
    source += "xref\n3 1\n" + decimal(pageOffset) + " 00000 n \n8 1\n" + decimal(contentOffset) +
              " 00000 n \ntrailer\n<< /Size 10 /Root 1 0 R /Prev " + std::to_string(table) + " >>\nstartxref\n" +
              std::to_string(next) + "\n%%EOF\n";
  }

  return source;
}
} // namespace reader_pdf::test
