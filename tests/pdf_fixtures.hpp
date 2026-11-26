// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace reader::test_pdf {
/** Original PDF objects and pixels; no third-party document or font fixture is embedded. */
enum class Variant {
  NORMAL,
  NO_OUTLINE,
  NO_TITLE,
  EMPTY,
  PROTECTED,
  CYCLIC_OUTLINE,
  INVALID_DESTINATION,
  EXTERNAL_ACTION
};

inline std::string stream(std::string contents) {
  return "<< /Length " + std::to_string(contents.size()) + " >>\nstream\n" + contents + "endstream";
}

inline std::string originalPdf(Variant variant = Variant::NORMAL) {
  std::vector<std::string> objects{
    "<< /Type /Catalog /Pages 2 0 R /Outlines 10 0 R >>",
    "<< /Type /Pages /Kids [3 0 R 5 0 R 7 0 R] /Count 3 >>",
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 144] /Resources << >> /Contents 4 0 R >>",
    stream("1 0 0 rg 0 0 72 72 re f\n"),
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 144 72] /Resources << >> /Contents 6 0 R >>",
    stream("0 1 0 rg 0 0 144 72 re f\n"),
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 144 216] /CropBox [36 36 108 180] /Rotate 90 /Resources << >> "
    "/Contents 8 0 R >>",
    stream("0 0 1 rg 0 0 144 216 re f\n"),
    "<< /Title <FEFF005000440046000A03A90020D83DDE42> >>",
    "<< /Type /Outlines /First 11 0 R /Last 13 0 R /Count 3 >>",
    "<< /Title (Red portrait) /Parent 10 0 R /Dest [3 0 R /Fit] /First 12 0 R /Last 12 0 R /Next 13 0 R /Count 1 >>",
    "<< /Title <FEFF0047007200650065006E002003A9> /Parent 11 0 R /Dest [5 0 R /Fit] >>",
    "<< /Title (Rotated crop) /Parent 10 0 R /Prev 11 0 R /A << /S /GoTo /D [7 0 R /Fit] >> >>"};

  if (variant == Variant::NO_OUTLINE) {
    objects[0] = "<< /Type /Catalog /Pages 2 0 R >>";
  } else if (variant == Variant::NO_TITLE) {
    objects[8] = "<< >>";
  } else if (variant == Variant::EMPTY) {
    objects[1] = "<< /Type /Pages /Kids [] /Count 0 >>";
  } else if (variant == Variant::PROTECTED) {
    objects.push_back(
      "<< /Filter /Standard /V 1 /R 2 /Length 40 /O <0000000000000000000000000000000000000000000000000000000000000000> "
      "/U <0000000000000000000000000000000000000000000000000000000000000000> /P -4 >>");
  } else if (variant == Variant::CYCLIC_OUTLINE) {
    objects[12] = "<< /Title (Cycle) /Parent 10 0 R /Prev 11 0 R /Next 11 0 R /Dest [7 0 R /Fit] >>";
  } else if (variant == Variant::INVALID_DESTINATION) {
    objects[12] = "<< /Title (Bad destination) /Parent 10 0 R /Prev 11 0 R /Dest [99 0 R /Fit] >>";
  } else if (variant == Variant::EXTERNAL_ACTION) {
    objects[12] = "<< /Title (Not a local destination) /Parent 10 0 R /Prev 11 0 R /A << /S /URI /URI "
                  "(https://example.invalid/not-opened) >> >>";
  }

  std::string result = "%PDF-1.7\n%Original Reader test data\n";
  std::vector<std::size_t> offsets;

  for (std::size_t index = 0; index < objects.size(); ++index) {
    offsets.push_back(result.size());
    result += std::to_string(index + 1) + " 0 obj\n" + objects[index] + "\nendobj\n";
  }

  const auto xref = result.size();
  std::ostringstream directory;

  directory << "xref\n0 " << objects.size() + 1 << "\n0000000000 65535 f \n";

  for (const auto offset : offsets) {
    directory << std::setfill('0') << std::setw(10) << offset << " 00000 n \n";
  }

  directory << "trailer\n<< /Size " << objects.size() + 1 << " /Root 1 0 R /Info 9 0 R";

  if (variant == Variant::PROTECTED) {
    directory << " /Encrypt 14 0 R /ID [<00112233445566778899AABBCCDDEEFF> <00112233445566778899AABBCCDDEEFF>]";
  }

  directory << " >>\nstartxref\n" << xref << "\n%%EOF\n";
  result += directory.str();

  return result;
}
} // namespace reader::test_pdf
