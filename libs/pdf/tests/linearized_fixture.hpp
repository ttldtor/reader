// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <array>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>
#include <utility>
#include <string_view>

namespace reader_pdf::test {
// Build the early/late classic-xref layout used by linearized documents.
// The original hint payload is inert; this fixture tests structural recognition,
// not hint interpretation or full linearization conformance.
inline std::string linearizedPdf(bool reusedGeneration = false) {
  const auto decimal = [](std::size_t value) {
    std::ostringstream text;
    text << std::setfill('0') << std::setw(10) << value;

    return text.str();
  };
  const auto stream = [](const std::string &data, const std::string &fields = {}) {
    return "<< /Length " + std::to_string(data.size()) + " " + fields + " >>\nstream\n" + data + "\nendstream";
  };

  std::string text = "%PDF-1.7\n";
  const auto linearized = text.size();
  text += "7 0 obj\n<< /Linearized 1 /L 0000000000 /H [0000000000 0000000000] "
          "/O 3 /E 0000000000 /N 1 /T 0000000000 >>\nendobj\n";
  const auto firstXref = text.size();
  text += "xref\n0 8\n0000000000 65535 f \n";
  const auto rows = text.size();
  text += std::string(7 * 20, ' ');
  text += "trailer\n<< /Size 8 /Root 1 0 R /Prev 0000000000 >>\nstartxref\n0\n%%EOF\n";

  const std::string rgb{"\xff\0\0\0\xff\0\0\0\xff\xff\xff\xff", 12};
  const std::vector<std::string> objects{
    "<< /Type /Catalog /Pages 2 0 R >>",
    "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] "
    "/Resources << /XObject << /Im0 5 0 R >> >> /Contents 4 0 R >>",
    stream("q 72 0 0 72 0 0 cm /Im0 Do Q"),
    stream(rgb, "/Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 /ColorSpace /DeviceRGB"),
    stream(std::string(44, '\0'), "/S 36")};

  std::array<std::size_t, 7> offsets{};

  for (std::size_t index = 0; index < objects.size(); ++index) {
    offsets[index] = text.size();
    text += std::to_string(index + 1) + " 0 obj\n" + objects[index] + "\nendobj\n";
  }

  offsets[6] = linearized;
  const auto mainXref = text.size();
  text += "xref\n0 1\n0000000000 65535 f \ntrailer\n<< /Size 8 /Root 1 0 R >>\nstartxref\n" +
          std::to_string(firstXref) + "\n%%EOF\n";

  for (std::size_t index = 0; index < offsets.size(); ++index) {
    text.replace(rows + index * 20, 20, decimal(offsets[index]) + " 00000 n \n");
  }

  const auto replace = [&](const std::string &key, std::size_t value) {
    text.replace(text.find(key) + key.size(), 10, decimal(value));
  };
  replace("/L ", text.size());
  replace("/H [", offsets[5]);
  text.replace(text.find("/H [") + 4 + 11, 10, decimal(mainXref - offsets[5]));
  replace("/E ", offsets[5]);
  replace("/T ", mainXref + std::string("xref\n0 1\n").size());
  replace("/Prev ", mainXref);

  if (reusedGeneration) {
    for (const auto &[from, to] : {std::pair{" 0 obj", " 1 obj"}, std::pair{" 0 R", " 1 R"},
                                  std::pair{" 00000 n ", " 00001 n "}}) {
      std::size_t position{};
      while ((position = text.find(from, position)) != std::string::npos) {
        text.replace(position, std::string_view(from).size(), to);
        position += std::string_view(to).size();
      }
    }
  }

  return text;
}
} // namespace reader_pdf::test
