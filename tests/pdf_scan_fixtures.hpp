// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace reader::test_pdf {
inline std::string scanBytes(std::string_view hex) {
  std::string result;
  result.reserve(hex.size() / 2);

  auto digit = [](char value) -> unsigned {
    return value <= '9' ? value - '0' : value - 'a' + 10;
  };

  for (std::size_t index = 0; index < hex.size(); index += 2) {
    result.push_back(static_cast<char>((digit(hex[index]) << 4) | digit(hex[index + 1])));
  }

  return result;
}

/** @brief Original 4x4 opaque JPEG encoded from a solid RGB color for a PDF fixture. */
inline std::string scanJpeg() {
  constexpr std::string_view hex =
    "ffd8fffe00104c61766336312e31392e31303000ffdb0043000804040404040505050505050606060606060606060606060607070708080807"
    "070706060707080808080909090808080809090a0a0a0c0c0b0b0e0e0e111114ffc4004c000101000000000000000000000000000000050101"
    "0100000000000000000000000000000006100100000000000000000000000000000000110100000000000000000000000000000000ffc00011"
    "080004000403011200021200031200ffda000c03010002110311003f00942bc4b0ffd9";
  return scanBytes(hex);
}

/** @return Original lossless 4x4 JP2 with constant RGB (50, 120, 190). */
inline std::string scanJpx() {
  return scanBytes(
    "0000000c6a5020200d0a870a00000014667479706a703220000000006a7032200000002d6a70326800000016696864720000000400000004"
    "0003070700000000000f636f6c7201000000000010000000a06a703263ff4fff51002f000000000004000000040000000000000000000000"
    "040000000400000000000000000003070101070101070101ff52000c00000001000104040001ff5c00074040484850ff6400250001437265"
    "61746564206279204f70656e4a5045472076657273696f6e20322e352e34ff90000a0000000000250001ff93cfb414088f9edb1fc1f20208"
    "90c7d40801ca3b3f808080ffd9");
}

/** @brief Input page descriptor for a deterministic, self-contained scan PDF. */
struct ScanPage {
  int width;
  int height;
  bool gray;
  bool jpeg;
  std::string samples;
  bool flate{};
  int rotation{};
  std::string widthPoints{"72"};
  std::string heightPoints{"72"};
  bool jpx{};
  std::string decodeParameters{};
  bool cmyk{};
};

/** @brief Construct an unencrypted PDF with original image streams and classic xref.
 * @param pages Full-page images with 8-bit RGB or grayscale samples, or one JPEG stream.
 * @param extraBytes Optional unreferenced stream size to exercise file admission.
 * @return Owning PDF bytes. Callers must provide valid dimensions and stream samples.
 */
inline std::string scanPdf(const std::vector<ScanPage> &pages, std::size_t extraBytes = 0) {
  std::vector<std::string> objects;
  objects.push_back("<< /Type /Catalog /Pages 2 0 R >>");
  std::string kids;

  for (std::size_t index = 0; index < pages.size(); ++index) {
    kids += std::to_string(3 + 3 * index) + " 0 R ";
  }

  objects.push_back("<< /Type /Pages /Kids [ " + kids + "] /Count " + std::to_string(pages.size()) + " >>");

  for (std::size_t index = 0; index < pages.size(); ++index) {
    const auto &page = pages[index];
    const auto imageId = 4 + 3 * index;
    const auto contentId = 5 + 3 * index;
    objects.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + page.widthPoints + " " + page.heightPoints +
                      "] /Rotate " + std::to_string(page.rotation) + " /Resources << /XObject << /Im0 " +
                      std::to_string(imageId) + " 0 R >> >> /Contents " + std::to_string(contentId) + " 0 R >>");
    const auto filter = page.jpx ? " /Filter /JPXDecode" : page.jpeg ? " /Filter /DCTDecode" : page.flate ? " /Filter /FlateDecode" : "";
    const auto color = page.gray ? "/DeviceGray" : page.cmyk ? "/DeviceCMYK" : "/DeviceRGB";
    objects.push_back("<< /Type /XObject /Subtype /Image /Width " + std::to_string(page.width) + " /Height " +
                      std::to_string(page.height) + " /ColorSpace " + color + " /BitsPerComponent 8" + filter +
                      page.decodeParameters + " /Length " + std::to_string(page.samples.size()) + " >>\nstream\n" +
                      page.samples + "\nendstream");
    const std::string commands = "q " + page.widthPoints + " 0 0 " + page.heightPoints + " 0 0 cm /Im0 Do Q\n";
    objects.push_back("<< /Length " + std::to_string(commands.size()) + " >>\nstream\n" + commands + "endstream");
  }

  if (extraBytes) {
    objects.push_back("<< /Length " + std::to_string(extraBytes) + " >>\nstream\n" + std::string(extraBytes, 'x') +
                      "\nendstream");
  }

  std::string result = "%PDF-1.7\n%Original Reader scan fixture\n";
  std::vector<std::size_t> offsets;

  for (const auto &object : objects) {
    offsets.push_back(result.size());
    result += std::to_string(offsets.size()) + " 0 obj\n" + object + "\nendobj\n";
  }

  const auto xref = result.size();
  std::ostringstream directory;
  directory << "xref\n0 " << objects.size() + 1 << "\n0000000000 65535 f \n";

  for (const auto offset : offsets) {
    directory << std::setfill('0') << std::setw(10) << offset << " 00000 n \n";
  }

  directory << "trailer\n<< /Size " << objects.size() + 1 << " /Root 1 0 R >>\nstartxref\n" << xref << "\n%%EOF\n";
  result += directory.str();

  return result;
}
} // namespace reader::test_pdf
