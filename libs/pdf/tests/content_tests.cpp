// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/content.hpp"
#include "content_fixtures.hpp"
#include "reader_pdf/pdf.hpp"
#include "test_font_fixture.hpp"
#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace {
using namespace reader_pdf;
using namespace reader_pdf::test;
using reader_pdf::detail::Color;

void check(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

Document open(const std::string &pdf, Limits limits = {}) {
  return Document::open({pdf.begin(), pdf.end()}, limits);
}

std::string withFont(const std::string &font, const std::string &commands, const std::string &mapping = {}) {
  const auto bytes = makeTrueTypeFixture();
  return classic({"<< /Type /Catalog /Pages 2 0 R >>",
                  "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 160 60] >>",
                  "<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>",
                  streamBytes(commands), font, "<< /Type /FontDescriptor /FontName /Test /FontFile2 7 0 R >>",
                  streamBytes(std::string(bytes.begin(), bytes.end()), "/Length1 " + std::to_string(bytes.size())),
                  streamBytes(mapping),
                  "<< /Type /Font /Subtype /CIDFontType2 /BaseFont /Test /FontDescriptor 6 0 R /CIDToGIDMap /Identity "
                  "/DW 700 /W [1 [720 820]] >>"});
}

void text() {
  const auto latin = open(withFont("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
                                   "BT /F1 18 Tf 5 35 Td [(Reader) -300 (PDF)] TJ 0 -25 Td (Chapter 1) Tj ET"));
  check(latin.pageText(0) == "Reader PDF\nChapter 1", "Text array, spacing or line movement changed");
  const auto image = latin.renderPage(0, 320, 120);
  check(std::count(image.pixels.begin(), image.pixels.end(), 0) > 200, "No text ink");
  const auto ttf = open(withFont("<< /Type /Font /Subtype /TrueType /BaseFont /Test /Encoding /WinAnsiEncoding "
                                 "/FirstChar 65 /LastChar 66 /Widths [700 800] /FontDescriptor 6 0 R >>",
                                 "BT /F1 40 Tf 10 10 Td (AB) Tj ET"));
  check(ttf.pageText(0) == "AB", "TrueType text");
  const auto glyphs = ttf.renderPage(0, 320, 120);
  check(std::count(glyphs.pixels.begin(), glyphs.pixels.end(), 0) > 100, "Embedded outline not rendered");
  const auto composite = open(withFont(
    "<< /Type /Font /Subtype /Type0 /BaseFont /Test /Encoding /Identity-H /DescendantFonts [9 0 R] /ToUnicode 8 0 R >>",
    "BT /F1 40 Tf 10 10 Td <00010002> Tj ET",
    "begincmap 1 begincodespacerange <0000> <FFFF> endcodespacerange 1 beginbfchar <0001> <0416> endbfchar 1 "
    "beginbfrange <0002> <0002> [<D83DDE42>] endbfrange endcmap"));
  check(composite.pageText(0) == "\xd0\x96\xf0\x9f\x99\x82", "ToUnicode map or surrogate pair");
  const auto cid = composite.renderPage(0, 320, 120);
  check(std::count(cid.pixels.begin(), cid.pixels.end(), 0) > 100, "CID glyphs not rendered");
}

void sharedFontPages() {
  constexpr int PAGE_COUNT = 20;
  std::string source = "BT /F 10 Tf 12 TL 10 980 Td ";
  for (int n = 0; n < 40; ++n) {
    source += "(A regular paragraph filled with words on a page of editable text.) Tj T* ";
  }
  source += " ET";
  std::vector<std::string> objects{"<< /Type /Catalog /Pages 2 0 R >>", "", streamBytes(source),
                                   "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"};
  std::string kids;
  for (int n = 0; n < PAGE_COUNT; ++n) {
    kids += std::to_string(n + 5) + " 0 R ";
    objects.push_back(
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 450 1000] /Resources << /Font << /F 4 0 R >> >> /Contents 3 0 R >>");
  }
  objects[1] = "<< /Type /Pages /Kids [ " + kids + "] /Count " + std::to_string(PAGE_COUNT) + " >>";
  auto document = open(classic(objects));
  check(document.pages().size() == PAGE_COUNT && document.pageText(0).size() == 2639 &&
          document.pageText(0) == document.pageText(PAGE_COUNT - 1),
        "Repeated font lost page content");
  auto image = document.renderPage(PAGE_COUNT - 1, 450, 1000, {}, [&](std::size_t) {
    document = open(mixed());
  });
  // Integrate coverage so the assertion also accepts antialiased narrow strokes.
  std::size_t ink{};

  for (auto component : image.pixels) {
    ink += 255 - component;
  }

  check(ink > 5000 * 255, "Cached glyphs lost after reentrant admission");
}

void denseText() {
  std::string source = "BT /F 10 Tf 12 TL 10 980 Td ";
  for (int line = 0; line < 80; ++line) {
    source += "(A regular paragraph filled with words on a page of editable text.) Tj T* ";
  }
  source += "ET";
  auto document = open(classic({"<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                                "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 450 1000] "
                                "/Resources << /Font << /F 5 0 R >> >> /Contents 4 0 R >>",
                                streamBytes(source), "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"}));

  // Compare the first and last line after thousands of glyphs have shared
  // the default render budget. Fractional coverage can round differently
  // after translation, so allow one pixel of total RGB error per line.
  const auto image = document.renderPage(0, 900, 2000);
  const auto stride = image.width * 3;
  const auto first = image.pixels.begin() + 24 * stride;
  const auto last = first + 79 * 24 * stride;
  check(std::count(first, first + 24 * stride, 0) > 500, "Empty first text row");
  int difference{};
  for (std::size_t i = 0; i < 24 * stride; ++i) {
    difference += std::abs(int(first[i]) - int(last[i]));
  }
  check(difference <= 3 * 255, "Dense text changed across rows");
}

std::string graphicsPdf(const std::string &commands, const std::string &resources,
                        std::vector<std::string> extra = {}) {
  std::vector<std::string> objects{
    "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 20 20] >>",
    "<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << " + resources + " >> >>", streamBytes(commands)};
  objects.insert(objects.end(), extra.begin(), extra.end());

  return classic(objects);
}

Color pixelColor(const Image &image, unsigned x, unsigned y) {
  const auto p = (y * image.width + x) * 3;

  return {image.pixels.at(p), image.pixels.at(p + 1), image.pixels.at(p + 2)};
}

void expandedImages() {
  const auto imagePdf = [](std::size_t width, std::size_t height, unsigned bits, const std::string &space,
                           const std::string &samples, const std::string &extra = {}, bool stencil = false,
                           std::vector<std::string> more = {}) {
    auto images = std::vector<std::string>{
      streamBytes(samples, "/Type /XObject /Subtype /Image /Width " + std::to_string(width) + " /Height " +
                             std::to_string(height) + (stencil ? " /ImageMask true " : " /ColorSpace " + space) +
                             " /BitsPerComponent " + std::to_string(bits) + " " + extra)};
    images.insert(images.end(), more.begin(), more.end());
    return graphicsPdf("1 0 0 rg q 20 0 0 20 0 0 cm /I Do Q", "/XObject << /I 5 0 R >>", std::move(images));
  };
  const auto bad = [&](const std::string &source, ErrorCode expected) {
    try {
      open(source);
      throw std::runtime_error("Invalid image profile accepted");
    } catch (const Error &error) {
      check(error.code() == expected, "Wrong image failure category");
    }
  };

  // Page information followed by one immediate generic region, white
  // center on a black 3x3 canvas. Exercise both grayscale and stencil use.
  const std::string jbig2{
      "\x00\x00\x00\x01\x30\x00\x01\x00\x00\x00\x13\x00\x00\x00\x03\x00\x00\x00"
      "\x03\x00\x00\x00\x00\x00\x00\x00\x00\x44\x00\x00\x00\x00\x00\x02\x26\x00"
      "\x01\x00\x00\x00\x1e\x00\x00\x00\x01\x00\x00\x00\x01\x00\x00\x00\x01\x00"
      "\x00\x00\x01\x04\x00\x00\xff\x00\xff\x00\xff\x00\xff\x84\xc7\xff\xac", 71};
  const auto bilevel = imagePdf(3, 3, 1, "/DeviceGray", jbig2,
      "/Filter [/JBIG2Decode] /DecodeParms [<< /JBIG2Globals 6 0 R >>]", false, {streamBytes("")});
  const auto grayPage = open(bilevel).renderPage(0, 3, 3);
  check(pixelColor(grayPage, 0, 0) == Color{0, 0, 0} && pixelColor(grayPage, 1, 1) == Color{255, 255, 255},
        "JBIG2 grayscale polarity");
  const auto stencilPage = open(imagePdf(3, 3, 1, "", jbig2, "/Filter /JBIG2Decode /Decode [1 0]", true))
                               .renderPage(0, 3, 3);
  check(pixelColor(stencilPage, 0, 0) == Color{255, 255, 255} && pixelColor(stencilPage, 1, 1) == Color{255, 0, 0},
        "JBIG2 stencil inversion");
  bad(imagePdf(3, 3, 8, "/DeviceGray", jbig2, "/Filter /JBIG2Decode"), ErrorCode::UNSUPPORTED);

  const auto inlineRgb = open(graphicsPdf("20 0 0 20 0 0 cm BI /W 1 /H 1 /CS /RGB /BPC 8 ID\r\n EI EI", ""));
  check(pixelColor(inlineRgb.renderPage(0, 3, 3), 1, 1) == Color{32, 69, 73}, "Inline binary EI and whitespace");
  const auto inlineMask = open(graphicsPdf("1 0 0 rg 20 0 0 20 0 0 cm BI /W 2 /H 1 /IM true ID @ EI", ""));
  const auto maskPixels = inlineMask.renderPage(0, 2, 1);
  check(pixelColor(maskPixels, 0, 0) == Color{255, 0, 0} && pixelColor(maskPixels, 1, 0) == Color{255, 255, 255},
        "Inline mask row padding");
  bad(graphicsPdf("BI /W 2 /H 1 /CS /RGB /BPC 8 ID abc EI", ""), ErrorCode::INVALID);

  const auto gray1 = imagePdf(3, 2, 1, "/DeviceGray", std::string{char(0xa0), char(0x40)});
  auto image = open(gray1).renderPage(0, 3, 2);
  check(pixelColor(image, 0, 0) == Color{255, 255, 255} && pixelColor(image, 1, 0) == Color{0, 0, 0} &&
          pixelColor(image, 2, 0) == Color{255, 255, 255} && pixelColor(image, 0, 1) == Color{0, 0, 0} &&
          pixelColor(image, 1, 1) == Color{255, 255, 255} && pixelColor(image, 2, 1) == Color{0, 0, 0},
        "Packed gray row padding changed pixels");
  const auto packedFlate = imagePdf(3, 2, 1, "/DeviceGray", "packed", "/Filter /FlateDecode");
  const auto delayed = open(packedFlate);
  bool admission{};
  unsigned decoderCalls{};
  const DecodeImage packedDecode = [&](auto bytes, auto encoding, auto width, auto height, auto channels, auto) {
    check(admission && encoding == ImageEncoding::FLATE && width == 1 && height == 2 && channels == 1 &&
            bytes.size() == 6, "One-bit Flate geometry or admission order changed");
    ++decoderCalls;

    return std::vector<std::uint8_t>{0xa0, 0x40};
  };
  auto delayedImage = delayed.renderPage(0, 3, 2, packedDecode, [&](auto) { admission = true; });
  check(delayedImage.pixels == image.pixels && decoderCalls == 1, "Deferred packed sample expansion changed pixels");
  struct Refused {};
  bool refused{};
  try {
    delayed.renderPage(0, 3, 2, packedDecode, [](auto) { throw Refused{}; });
  } catch (const Refused &) {
    refused = true;
  }
  check(refused && decoderCalls == 1, "Rejected output decoded a packed scan");
  image = open(imagePdf(3, 1, 2, "/DeviceGray", std::string(1, char(0x1c)))).renderPage(0, 3, 1);
  check(pixelColor(image, 0, 0) == Color{0, 0, 0} && pixelColor(image, 1, 0) == Color{85, 85, 85} &&
          pixelColor(image, 2, 0) == Color{255, 255, 255},
        "Two-bit gray scale");
  image = open(imagePdf(3, 1, 4, "/DeviceGray", std::string{char(0x18), char(0xf0)})).renderPage(0, 3, 1);
  check(pixelColor(image, 0, 0) == Color{17, 17, 17} && pixelColor(image, 1, 0) == Color{136, 136, 136} &&
          pixelColor(image, 2, 0) == Color{255, 255, 255},
        "Four-bit gray scale");
  image = open(imagePdf(2, 1, 16, "/DeviceGray", std::string{0, 0, char(255), char(255)})).renderPage(0, 2, 1);
  check(pixelColor(image, 0, 0) == Color{0, 0, 0} && pixelColor(image, 1, 0) == Color{255, 255, 255},
        "Sixteen-bit sample scaling");

  const std::string table{0, 0, 0, char(255), 0, 0, 0, char(255), 0};
  image = open(imagePdf(3, 1, 2, "[/Indexed /DeviceRGB 2 6 0 R]", std::string(1, char(0x18)), "", false,
                        {streamBytes(table)})).renderPage(0, 3, 1);
  check(pixelColor(image, 0, 0) == Color{0, 0, 0} && pixelColor(image, 1, 0) == Color{255, 0, 0} &&
          pixelColor(image, 2, 0) == Color{0, 255, 0},
        "Packed indexed labels were scaled as colors");

  for (const bool invert : {false, true}) {
    image = open(imagePdf(3, 1, 1, "", std::string(1, char(0xa0)), invert ? "/Decode [1 0]" : "", true))
              .renderPage(0, 3, 1);
    check(pixelColor(image, 0, 0) == (invert ? Color{255, 0, 0} : Color{255, 255, 255}) &&
            pixelColor(image, 1, 0) == (invert ? Color{255, 255, 255} : Color{255, 0, 0}) &&
            pixelColor(image, 2, 0) == pixelColor(image, 0, 0),
          "Stencil transparency, paint color or inversion changed");
  }

  const Inflate copy = [](auto bytes, std::size_t limit, auto stop) {
    check(!stop.stop_requested() && bytes.size() <= limit, "Incorrect predictor inflation cap");

    return std::vector<std::uint8_t>(bytes.begin(), bytes.end());
  };
  const auto expand = [&](const std::string &source) {
    return Document::open({source.begin(), source.end()}, {}, {}, copy);
  };
  const auto predictor = [&](const std::string &samples, unsigned value, unsigned bits = 8) {
    return imagePdf(3, 2, bits, "/DeviceGray", samples,
                    "/Filter /FlateDecode /DecodeParms << /Predictor " + std::to_string(value) +
                      " /Columns 3 /Colors 1 /BitsPerComponent " + std::to_string(bits) + " >>");
  };
  for (auto number : {12u, 15u}) {
    const std::string packed = number == 12 ? std::string{2, 10, 20, 30, 2, 5, 5, 5}
                                          : std::string{1, 10, 10, 10, 4, 5, 5, 5};
    image = expand(predictor(packed, number)).renderPage(0, 3, 2);
    check(pixelColor(image, 0, 0) == Color{10, 10, 10} && pixelColor(image, 2, 0) == Color{30, 30, 30} &&
            pixelColor(image, 0, 1) == Color{15, 15, 15} && pixelColor(image, 2, 1) == Color{35, 35, 35},
          "PNG predictor reconstruction");
  }
  image = expand(predictor(std::string{10, 10, 10, 15, 10, 10}, 2)).renderPage(0, 3, 2);
  check(pixelColor(image, 2, 0) == Color{30, 30, 30} && pixelColor(image, 2, 1) == Color{35, 35, 35},
        "TIFF horizontal sample differencing");
  image = expand(predictor(std::string{char(0xe0), char(0x60)}, 2, 1)).renderPage(0, 3, 2);
  check(pixelColor(image, 0, 0) == Color{255, 255, 255} && pixelColor(image, 1, 0) == Color{0, 0, 0} &&
          pixelColor(image, 2, 0) == Color{255, 255, 255}, "Packed TIFF differencing");

  // These small marker-only streams test profile classification. Full JPEG
  // validation remains the render-time decoder's responsibility.
  std::string jpegMarkers{char(255), char(216), char(255), char(192), 0, 17,
                          8, 0, 4, 0, 4, 3, 1, 0x11, 0, 2, 0x11, 0, 3, 0x11, 0, char(255), char(218)};
  const auto jpegProfile = [&](const std::string &markers, unsigned transform) {
    return imagePdf(4, 4, 8, "/DeviceRGB", markers,
                    "/Filter /DCTDecode /Metadata 999 0 R /DecodeParms << /Columns 4 /Rows 4 /Colors 3 "
                    "/QFactor 0.125 /ColorTransform " + std::to_string(transform) + " >>");
  };
  check(open(jpegProfile(jpegMarkers, 1)).pages().size() == 1, "Default JPEG transform rejected");
  bad(jpegProfile(jpegMarkers, 0), ErrorCode::UNSUPPORTED);
  jpegMarkers[12] = 'R';
  jpegMarkers[15] = 'G';
  jpegMarkers[18] = 'B';
  check(open(jpegProfile(jpegMarkers, 0)).pages().size() == 1, "Explicit RGB JPEG transform rejected");
  bad(jpegProfile(jpegMarkers, 1), ErrorCode::UNSUPPORTED);
  check(open(imagePdf(1, 1, 8, "/DeviceRGB", std::string{40, 100, char(200)}, "/Metadata 999 0 R")).pages().size() == 1,
        "Inert image metadata was resolved");

  const auto chained = imagePdf(1, 1, 8, "/DeviceRGB", "outer",
                                "/Filter [/FlateDecode /DCTDecode] /DecodeParms [null <<>>]");
  bool admitted{};
  unsigned decoded{};
  const auto nested = Document::open({chained.begin(), chained.end()}, {}, {}, [](auto bytes, auto limit, auto) {
    check(bytes.size() == 5 && limit >= 3, "Wrong outer Flate input");

    return std::vector<std::uint8_t>{7, 8, 9};
  });
  const DecodeImage jpeg = [&](auto bytes, auto type, auto width, auto height, auto channels, auto) {
    check(admitted && type == ImageEncoding::JPEG && width == 1 && height == 1 && channels == 3 &&
            bytes.size() == 3 && bytes[0] == 7 && bytes[2] == 9, "Filtered JPEG lost owner or admission order");
    ++decoded;

    return std::vector<std::uint8_t>{40, 100, 200};
  };
  image = nested.renderPage(0, 1, 1, jpeg, [&](auto) { admitted = true; });
  check(decoded == 1 && pixelColor(image, 0, 0) == Color{40, 100, 200}, "Filtered JPEG decoding");
  bad(chained, ErrorCode::UNSUPPORTED);

  const auto color = imagePdf(1, 1, 8, "[/ICCBased 6 0 R]", std::string{char(40), char(100), char(200)}, "", false,
                              {streamBytes("Original profile placeholder", "/N 3 /Alternate /DeviceRGB /Range [0 1 0 1 0 1]")});
  check(pixelColor(open(color).renderPage(0, 1, 1), 0, 0) == Color{40, 100, 200}, "ICCBased alternate components");
  std::vector<std::string> book{"<< /Type /Catalog /Pages 2 0 R >>", ""};
  std::string kids;
  for (unsigned i = 0; i < 74; ++i) {
    kids += std::to_string(i + 3) + " 0 R ";
    book.push_back("<< /Type /Page /Parent 2 0 R /Contents 77 0 R /Resources << /XObject << /I 78 0 R >> >> >>");
  }
  book[1] = "<< /Type /Pages /Count 74 /Kids [" + kids + "] /MediaBox [0 0 20 20] >>";
  book.push_back(streamBytes("1 0 0 rg q 20 0 0 20 0 0 cm /I Do Q"));
  book.push_back(streamBytes("packed", "/Type /XObject /Subtype /Image /Width 1748 /Height 2480 "
                                      "/BitsPerComponent 1 /ImageMask true /Filter [/FlateDecode]"));
  Limits small;
  small.maxSyntaxBytes = 8 * 1024 * 1024;
  const auto scanBook = open(classic(book), small);
  check(scanBook.pages().size() == 74, "Packed scans accumulated decoded pages during open");
  const auto stencilImage = scanBook.renderPage(73, 1, 1, [](auto, auto type, auto width, auto height, auto components, auto) {
    check(type == ImageEncoding::FLATE && width == 219 && height == 2480 && components == 1,
          "Large stencil decoder received expanded sample geometry");

    return std::vector<std::uint8_t>(width * height);
  });
  check(pixelColor(stencilImage, 0, 0) == Color{255, 0, 0}, "Deferred large stencil lost its paint color");

  Limits basic;
  basic.basicStructureOnly = true;
  for (const auto &source : {gray1, color, chained, jpegProfile(jpegMarkers, 0),
                            imagePdf(1, 1, 8, "/DeviceGray", std::string(1, char(0)),
                                     "/DecodeParms <<>>")}) {
    try {
      open(source, basic);
      throw std::runtime_error("Eager compatibility entered extended image preparation");
    } catch (const Error &error) {
      check(error.code() == ErrorCode::UNSUPPORTED, "Wrong eager image rejection");
    }
  }

  bad(imagePdf(1, 1, 8, "[/ICCBased 6 0 R]", std::string(1, char(40)), "", false,
               {streamBytes("", "/N 1 /Alternate /DeviceRGB")}), ErrorCode::INVALID);
  bad(imagePdf(1, 1, 8, "[/ICCBased 6 0 R]", std::string(1, char(40)), "", false,
               {streamBytes("", "/N 1 /Range [-1 1]")}), ErrorCode::UNSUPPORTED);
  bad(imagePdf(2, 2, 1, "/DeviceGray", std::string(1, char(255))), ErrorCode::INVALID);
  bad(imagePdf(1, 1, 1, "", std::string(1, 0), "/Decode [0 0]", true), ErrorCode::INVALID);

  bool failed{};
  try {
    expand(predictor(std::string{2, 10, 20, 30, 2, 5, 5}, 12));
  } catch (const Error &error) {
    failed = error.code() == ErrorCode::INVALID;
  }
  check(failed, "Truncated PNG predictor row accepted");

  const auto filtered = predictor(std::string{2, 10, 20, 30, 2, 5, 5, 5}, 12);
  failed = false;
  try {
    Document::open({filtered.begin(), filtered.end()}, {}, {}, [](auto, auto limit, auto) {
      return std::vector<std::uint8_t>(limit + 1);
    });
  } catch (const Error &error) {
    failed = error.code() == ErrorCode::LIMIT;
  }
  check(failed, "Inflater exceeded the declared packed-image cap");

  struct ClientFailure {};
  bool client{};
  try {
    Document::open({filtered.begin(), filtered.end()}, {}, {}, [](auto, auto, auto) -> std::vector<std::uint8_t> {
      throw ClientFailure{};
    });
  } catch (const ClientFailure &) {
    client = true;
  }
  check(client, "Packed-image expansion swallowed a client exception");

  std::stop_source stop;
  bool invoked{};
  failed = false;
  try {
    Document::open({filtered.begin(), filtered.end()}, {}, stop.get_token(), [&](auto, auto, auto) {
      invoked = true;
      stop.request_stop();

      return std::vector<std::uint8_t>{2, 10, 20, 30, 2, 5, 5, 5};
    });
  } catch (const Error &error) {
    failed = error.code() == ErrorCode::CANCELLED;
  }
  check(invoked && failed, "Packed-image expansion did not observe cancellation");

}

void indexedPaletteSize() {
  const auto indexed = [](const std::string &table) {
    return open(graphicsPdf(
      "q 20 0 0 20 0 0 cm /I Do Q", "/XObject << /I 5 0 R >>",
      {streamBytes(std::string(1, char(255)), "/Type /XObject /Subtype /Image /Width 1 /Height 1 "
                                              "/BitsPerComponent 8 /ColorSpace [/Indexed /DeviceCMYK 255 6 0 R]"),
       streamBytes(table)}));
  };

  std::string table(256 * 4, char(0));
  table.back() = char(255);
  const auto image = indexed(table).renderPage(0, 20, 20);
  check(pixelColor(image, 2, 2) == Color{35, 31, 32}, "Last four-component palette entry lost");

  table.pop_back();
  try {
    indexed(table);
    throw std::runtime_error("Incomplete four-component palette accepted");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::INVALID, "Wrong failure for incomplete indexed palette");
  }
}

void graphicsPrograms() {
  const auto clip =
    open(graphicsPdf("/Span << /MCID 0 >> BDC q 1 1 m 19 1 l 1 19 l h W n 1 0 0 rg 0 0 20 20 re f Q EMC "
                     "0 0 1 rg 18 18 2 2 re f",
                     ""));
  auto image = clip.renderPage(0, 20, 20);
  check(pixelColor(image, 3, 15) == Color{255, 0, 0}, "General clipping lost its interior");
  check(pixelColor(image, 15, 5) == Color{255, 255, 255}, "General clipping painted its exterior");
  check(pixelColor(image, 19, 0) == Color{0, 0, 255}, "Restoring graphics state did not restore clipping");

  auto fractional = open(graphicsPdf("q 0 0 m 20 0 l 0 20 l h W n 0.5 0 19.5 20 re W n "
                                     "1 0 0 rg 0 0 20 20 re f Q", ""));
  const auto edge = pixelColor(fractional.renderPage(0, 20, 20), 0, 19);
  check(edge[0] == 255 && std::abs(int(edge[1]) - 128) <= 1 && edge[1] == edge[2],
        "A rectangular clip reduced fractional coverage twice");

  Limits maskLimits;
  maskLimits.maxWorkUnits = 200000;
  const auto bounded = open(graphicsPdf(
      "0 0 m 20 0 l 0 20 l h W n 1 0 0 rg 1 1 1 1 re f 15 15 1 1 re f 0 0 1 rg 7 7 1 1 re f", ""), maskLimits);
  const auto smallMarks = bounded.renderPage(0, 400, 400);
  check(pixelColor(smallMarks, 30, 370) == Color{255, 0, 0} && pixelColor(smallMarks, 310, 90) == Color{255, 255, 255} &&
        pixelColor(smallMarks, 150, 250) == Color{0, 0, 255}, "Clip work or coverage escaped the mark bounds");

  auto reset = open(graphicsPdf("1 0 0 rg /DeviceGray cs 0 0 20 20 re f", ""));
  check(pixelColor(reset.renderPage(0, 20, 20), 5, 5) == Color{0, 0, 0}, "Color space selection initial color");

  auto grouped =
    open(graphicsPdf("/A gs /F Do", "/ExtGState << /A << /ca 0.5 >> >> /XObject << /F 5 0 R >>",
                     {streamBytes("1 0 0 rg 0 0 15 20 re f 5 0 15 20 re f",
                                  "/Type /XObject /Subtype /Form /BBox [0 0 20 20] /Group << /S /Transparency >>")}));
  image = grouped.renderPage(0, 20, 20);
  check(pixelColor(image, 2, 2) == Color{255, 128, 128} && pixelColor(image, 10, 2) == Color{255, 128, 128},
        "Transparency group alpha applied more than once");

  const auto groupText = open(graphicsPdf(
    "BT /T 10 Tf (Before) Tj ET /F Do BT /T 10 Tf (After) Tj ET",
    "/XObject << /F 5 0 R >> /Font << /T 6 0 R >>",
    {streamBytes("BT /T 10 Tf (Grouped) Tj ET",
                 "/Type /XObject /Subtype /Form /BBox [0 0 20 20] /Group << /S /Transparency >>"),
     "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"}));
  check(groupText.pageText(0) == "Before\nGrouped\nAfter", "Transparency group lost text or changed reading order");

  auto stateDash = open(graphicsPdf("/A gs 0 10 m 20 10 l S", "/ExtGState << /A << /LW 2 /D [[4 2] 0] >> >>"));
  image = stateDash.renderPage(0, 20, 20);
  check(pixelColor(image, 1, 10)[0] == 0 && pixelColor(image, 4, 10)[0] == 255, "Graphics state dash entry");

  auto blend = open(graphicsPdf("1 0 0 rg 0 0 20 20 re f q /A gs 0 0 1 rg 0 0 10 20 re f Q "
                                "q /M gs 0 1 1 rg 10 0 10 20 re f Q",
                                "/ExtGState << /A << /ca 0.5 >> /M << /BM /Multiply >> >>"));
  image = blend.renderPage(0, 20, 20);
  check(pixelColor(image, 2, 2) == Color{128, 0, 128}, "Fill alpha compositing");
  check(pixelColor(image, 12, 2) == Color{0, 0, 0}, "Multiply blend compositing");

  auto mask = open(graphicsPdf(
    "/A gs 1 0 0 rg 0 0 20 20 re f", "/ExtGState << /A << /SMask << /S /Luminosity /G 5 0 R /BC [0] >> >> >>",
    {streamBytes("0.5 g 0 0 10 20 re f",
                 "/Type /XObject /Subtype /Form /BBox [0 0 20 20] /Group << /S /Transparency >>")}));
  image = mask.renderPage(0, 20, 20);
  check(pixelColor(image, 2, 2) == Color{255, 127, 127}, "Luminosity mask interior");
  check(pixelColor(image, 12, 2) == Color{255, 255, 255}, "Luminosity mask backdrop");

  auto shade = open(graphicsPdf("/S sh", "/Shading << /S << /ShadingType 2 /ColorSpace /DeviceRGB "
                                         "/Coords [0 0 20 0] /Function << /FunctionType 2 /Domain [0 1] "
                                         "/C0 [1 0 0] /C1 [0 0 1] /N 1 >> /Extend [true true] >> >>"));
  image = shade.renderPage(0, 20, 20);
  check(pixelColor(image, 0, 5)[0] > 240 && pixelColor(image, 19, 5)[2] > 240, "Axial shading direction");
  check(std::abs(int(pixelColor(image, 10, 5)[0]) - 121) <= 1, "Axial shading interpolation");

  auto radial = open(graphicsPdf(
    "/S sh", "/Shading << /S << /ShadingType 3 /ColorSpace /DeviceGray "
             "/Coords [10 10 0 10 10 10] /Function << /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >> "
             "/Extend [true true] >> >>"));
  image = radial.renderPage(0, 20, 20);
  check(pixelColor(image, 10, 10)[0] > 230 && pixelColor(image, 0, 10)[0] < 20, "Radial shading distance");

  auto dashed = open(graphicsPdf("2 w [4 2] 0 d 0 10 m 20 10 l S", ""));
  image = dashed.renderPage(0, 20, 20);
  check(pixelColor(image, 1, 10)[0] == 0 && pixelColor(image, 4, 10)[0] == 255 && pixelColor(image, 7, 10)[0] == 0,
        "Dashed stroke pattern");

  for (const std::string kind : {"Separation /Ink", "DeviceN [/Ink]"}) {
    const auto fullTint = open(graphicsPdf("/CS cs 0 0 20 20 re f", "/ColorSpace << /CS [/" + kind +
      " /DeviceGray << /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>] >>"));
    check(pixelColor(fullTint.renderPage(0, 20, 20), 5, 5) == Color{0, 0, 0}, "Spot color must start at full tint");
  }

  const auto process = open(graphicsPdf("/CS cs 1 0 scn 0 0 20 20 re f",
      "/ColorSpace << /CS [/DeviceN [/Cyan /Black] /DeviceCMYK 5 0 R] >>",
      {streamBytes("{0 2 1 roll 0 3 1 roll}", "/FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1 0 1]")}));
  check(pixelColor(process.renderPage(0, 20, 20), 5, 5) == Color{0, 174, 239}, "DeviceN process ink order");
  try {
    (void)open(graphicsPdf("/CS cs 1 0 scn 0 0 20 20 re f",
      "/ColorSpace << /CS [/DeviceN [/Varnish /Black] /DeviceCMYK 5 0 R] >>"));
    check(false, "Unsupported spot mapped to process color");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::UNSUPPORTED, "Unknown ink classification");
  }

  try {
    (void)open(graphicsPdf("/CS cs 1 0 scn 0 0 20 20 re f",
      "/ColorSpace << /CS [/DeviceN [/Cyan /Black] /DeviceCMYK 5 0 R] >>",
      {streamBytes("{pop pop 0 0 0 0}", "/FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1 0 1]")}));
    check(false, "Non-projecting DeviceN tint function ignored");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::UNSUPPORTED, "DeviceN tint classification");
  }

  const auto sampled = open(graphicsPdf("/CS cs 1 0 scn 0 0 20 20 re f",
      "/ColorSpace << /CS [/DeviceN [/Cyan /Black] /DeviceCMYK 5 0 R] >>",
      {streamBytes(std::string{0, 0, 0, 0, char(255), 0, 0, 0, 0, 0, 0, char(255), char(255), 0, 0, char(255)},
                   "/FunctionType 0 /Domain [0 1 0 1] /Range [0 1 0 1 0 1 0 1] /Size [2 2] /BitsPerSample 8")}));
  check(pixelColor(sampled.renderPage(0, 20, 20), 5, 5) == Color{0, 174, 239}, "DeviceN projection grid");

  const auto calibrated = open(graphicsPdf("/CS cs 1 0 0 scn 0 0 20 20 re f",
      "/ColorSpace << /CS [/CalRGB << /WhitePoint [.9505 1 1.089] /Gamma [2.2 2.2 2.2] "
      "/Matrix [.4124 .2126 .0193 .3576 .7152 .1192 .1805 .0722 .9505] >>] >>"));
  check(pixelColor(calibrated.renderPage(0, 20, 20), 5, 5) == Color{255, 0, 0}, "Calibrated RGB primary");

  auto spot =
    open(graphicsPdf("/CS cs 1 scn 0 0 20 20 re f", "/ColorSpace << /CS [/Separation /Ink /DeviceCMYK 5 0 R] >>",
                     {streamBytes("{0 0 0 4 -1 roll}", "/FunctionType 4 /Domain [0 1] /Range [0 1 0 1 0 1 0 1]")}));
  image = spot.renderPage(0, 20, 20);
  check(pixelColor(image, 5, 5) == Color{35, 31, 32}, "Separation calculator mapping");

  const std::string rgb{char(40), char(100), char(200)};
  auto indexed = open(graphicsPdf(
    "q 20 0 0 20 0 0 cm /I Do Q", "/XObject << /I 5 0 R >>",
    {streamBytes(std::string(1, char(255)), "/Type /XObject /Subtype /Image /Width 1 /Height 1 "
                                            "/BitsPerComponent 8 /ColorSpace [/Indexed /DeviceRGB 0 6 0 R]"),
     streamBytes(rgb)}));
  image = indexed.renderPage(0, 20, 20);
  check(pixelColor(image, 2, 2) == Color{40, 100, 200}, "Single-entry indexed palette mapping");

  auto cmyk =
    open(graphicsPdf("q 20 0 0 20 0 0 cm /I Do Q", "/XObject << /I 5 0 R >>",
                     {streamBytes(std::string{char(255), 0, 0, 0}, "/Type /XObject /Subtype /Image /Width 1 /Height 1 "
                                                                   "/BitsPerComponent 8 /ColorSpace /DeviceCMYK")}));
  image = cmyk.renderPage(0, 20, 20);
  check(pixelColor(image, 2, 2) == Color{0, 174, 239}, "Four-channel image conversion");
}

void tilingPatterns() {
  const auto pattern = streamBytes("1 0 0 rg 0 0 2 4 re f",
      "/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 2 /BBox [0 0 4 4] "
      "/XStep 4 /YStep 4 /Matrix [1 0 0 1 1 0] /Resources << >>");
  const auto input = graphicsPdf("q 1 0 0 1 2 0 cm /Pattern cs /Tile scn 0 0 11 20 re f Q "
                                 "0 0 1 rg 15 0 5 20 re f", "/Pattern << /Tile 5 0 R >>", {pattern});
  const auto image = open(input).renderPage(0, 20, 20);

  for (unsigned y = 0; y < 20; ++y) {
    for (unsigned x = 0; x < 20; ++x) {
      Color expected{255, 255, 255};
      if (x >= 2 && x < 13 && (x + 3) % 4 < 2) {
        expected = {255, 0, 0};
      }
      if (x >= 15) {
        expected = {0, 0, 255};
      }
      check(pixelColor(image, x, y) == expected, "Tile origin, repeated cell, clip or graphics restore");
    }
  }

  Limits basic;
  basic.basicStructureOnly = true;
  try {
    (void)open(input, basic);
    check(false, "Pattern escaped the extended profile");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::UNSUPPORTED, "Basic pattern classification");
  }
  const auto form = streamBytes("/Named cs /Tile scn 0 0 20 20 re f",
      "/Type /XObject /Subtype /Form /BBox [0 0 20 20] /Resources << /ColorSpace << /Named [/Pattern] >> "
      "/Pattern << /Tile 6 0 R >> >>");
  const auto nested = open(graphicsPdf("/F Do", "/XObject << /F 5 0 R >>", {form, pattern}));
  const auto cells = nested.renderPage(0, 20, 20);
  check(pixelColor(cells, 1, 3) == Color{255, 0, 0} && pixelColor(cells, 3, 3) == Color{255, 255, 255},
        "Named pattern in a page-aligned form");

  const auto tiny = streamBytes("0 0 1 1 re f", "/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 "
                                                  "/BBox [0 0 1 1] /XStep 0.00001 /YStep 0.00001 /Resources << >>");
  try {
    (void)open(graphicsPdf("/Pattern cs /T scn 0 0 20 20 re f", "/Pattern << /T 5 0 R >>", {tiny}));
    check(false, "Tile count limit bypassed");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::LIMIT, "Pattern cell budget");
  }
  check(!open(graphicsPdf("BT 4 M 1 j 2 J ET 0 0 3 3 re f", "")).renderPage(0, 20, 20).pixels.empty(),
        "General line parameters in a text object");
}

void extendedClipping() {
  const auto resources = "/Font << /F << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >>";
  const auto painted = open(graphicsPdf("1 0 0 rg BT /F 10 Tf 2 4 Td (A) Tj (B) Tj ET", resources));
  const auto clipped = open(graphicsPdf("BT /F 10 Tf 7 Tr 2 4 Td (A) Tj (B) Tj ET 1 0 0 rg 0 0 20 20 re f", resources));
  const auto direct = painted.renderPage(0, 80, 80);
  const auto mask = clipped.renderPage(0, 80, 80);
  int maximum{};
  std::size_t total{};
  for (std::size_t n = 0; n < direct.pixels.size(); ++n) {
    const auto delta = std::abs(int(direct.pixels[n]) - int(mask.pixels[n]));
    maximum = std::max(maximum, delta);
    total += static_cast<unsigned>(delta);
  }
  // The combined clip splits scanlines at vertices from both letters.
  // Direct text samples each glyph separately, so curved edges can differ.
  check(maximum <= 8 && total < direct.pixels.size() / 8,
        "Text clip must combine glyphs until ET without painting the text twice");

  const auto form = streamBytes("1 0 0 rg -20 -20 40 40 re f",
      "/Type /XObject /Subtype /Form /Matrix [1 1 -1 1 10 0] /BBox [0 0 10 10]");
  const auto rotated = open(graphicsPdf("/F Do", "/XObject << /F 5 0 R >>", {form})).renderPage(0, 20, 20);
  check(pixelColor(rotated, 10, 10) == Color{255, 0, 0} && pixelColor(rotated, 2, 2) == Color{255, 255, 255},
        "Transformed form must clip to its quadrilateral");
}

void imageSoftMasks() {
  const auto masked = [](const std::string &pixels, unsigned width, const std::string &extra = {},
                         const std::string &state = {}, const std::string &commands = {}) {
    return graphicsPdf(
      "0 0 1 rg 0 0 20 20 re f " + commands + " 20 0 0 20 0 0 cm /I Do", "/XObject << /I 5 0 R >> " + state,
      {streamBytes(std::string{char(255), 0, 0}, "/Type /XObject /Subtype /Image /Width 1 /Height 1 "
                                                 "/BitsPerComponent 8 /ColorSpace /DeviceRGB /SMask 6 0 R"),
       streamBytes(pixels, "/Type /XObject /Subtype /Image /Width " + std::to_string(width) +
                             " /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray " + extra)});
  };
  auto doc = open(masked(std::string{0, char(128)}, 2));
  auto image = doc.renderPage(0, 8, 4);
  check(pixelColor(image, 0, 0) == Color{0, 0, 255} && pixelColor(image, 7, 0) == Color{128, 0, 127},
        "Image opacity or independent mask dimensions");
  const auto inverse = open(masked(std::string{0, char(128)}, 2, "/Decode [1 0]")).renderPage(0, 8, 4);
  check(pixelColor(inverse, 0, 0) == Color{255, 0, 0} && pixelColor(inverse, 7, 0) == Color{127, 0, 128},
        "Soft mask decode mapping");
  const auto smooth = open(masked(std::string{0, char(255)}, 2, "/Interpolate true")).renderPage(0, 8, 4);
  const unsigned expected[] = {0, 0, 32, 96, 159, 223, 255, 255};
  for (unsigned x = 0; x < 8; ++x) {
    check(pixelColor(smooth, x, 0)[0] == expected[x], "Soft mask interpolation");
  }
  const auto alpha =
    open(masked(std::string(1, char(128)), 1, {}, "/ExtGState << /G << /ca 0.5 >> >>", "/G gs")).renderPage(0, 8, 4);
  check(pixelColor(alpha, 0, 0) == Color{64, 0, 191}, "Image opacity with constant alpha");

  const auto external =
    graphicsPdf("0 0 1 rg 0 0 20 20 re f /G gs 0 0 10 20 re W n 20 0 0 20 0 0 cm /I Do",
                "/XObject << /I 5 0 R >> /ExtGState << /G << /SMask << /S /Luminosity /G 7 0 R /BC [0] >> >> >>",
                {streamBytes(std::string{char(255), 0, 0}, "/Type /XObject /Subtype /Image /Width 1 /Height 1 "
                                                           "/BitsPerComponent 8 /ColorSpace /DeviceRGB /SMask 6 0 R"),
                 streamBytes(std::string(1, char(255)), "/Type /XObject /Subtype /Image /Width 1 /Height 1 "
                                                        "/BitsPerComponent 8 /ColorSpace /DeviceGray"),
                 streamBytes("0 g 0 0 20 20 re f",
                             "/Type /XObject /Subtype /Form /BBox [0 0 20 20] /Group << /S /Transparency >>")});
  const auto overrideMask = open(external).renderPage(0, 8, 4);
  check(pixelColor(overrideMask, 1, 0) == Color{255, 0, 0} && pixelColor(overrideMask, 6, 0) == Color{0, 0, 255},
        "Image mask overrides graphics-state mask while preserving path clipping");

  auto compressed = open(masked("fake", 2, "/Filter /FlateDecode"));
  unsigned admitted{}, calls{};
  try {
    (void)compressed.renderPage(0, 8, 4, {}, [&](std::size_t) {
      ++admitted;
    });
    check(false, "Missing soft-mask decoder accepted");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::UNSUPPORTED && admitted == 0, "Mask decoder preflight or admission ordering");
  }
  const auto decode = [&](auto, ImageEncoding encoding, std::size_t width, std::size_t height, unsigned components,
                          auto) {
    check(admitted == 1 && encoding == ImageEncoding::FLATE && width == 2 && height == 1 && components == 1,
          "Mask decoded before admission or with different geometry");
    ++calls;
    return std::vector<std::uint8_t>{0, 128};
  };
  const auto decoded = compressed.renderPage(0, 8, 4, decode, [&](std::size_t bytes) {
    check(bytes == 96, "Masked image pixel admission");
    ++admitted;
  });
  check(calls == 1 && decoded.pixels == image.pixels, "Deferred image soft-mask result");

  struct Rejected {};

  calls = 0;
  try {
    (void)compressed.renderPage(0, 8, 4, decode, [](std::size_t) {
      throw Rejected{};
    });
    check(false, "Masked image admission exception lost");
  } catch (const Rejected &) {
  }
  check(calls == 0, "Mask decoded after rejected admission");
  try {
    (void)compressed.renderPage(0, 8, 4, [](auto, auto, auto, auto, auto, auto) {
      return std::vector<std::uint8_t>(1);
    });
    check(false, "Wrong mask decoder sample count accepted");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::INVALID, "Mask sample mismatch category");
  }

  auto replacement = open(graphicsPdf("0 1 0 rg 0 0 20 20 re f", ""));
  const auto reentrant = compressed.renderPage(0, 8, 4, [&](auto, auto, auto, auto, auto, auto) {
    compressed = replacement;
    return std::vector<std::uint8_t>{0, 128};
  });
  check(reentrant.pixels == image.pixels, "Mask source lifetime during reentrant decoder");

  const auto large =
    graphicsPdf("20 0 0 20 0 0 cm /I Do", "/XObject << /I 5 0 R >>",
                {streamBytes("parent", "/Type /XObject /Subtype /Image /Width 4 /Height 4 "
                                       "/BitsPerComponent 8 /ColorSpace /DeviceRGB /Filter /FlateDecode /SMask 6 0 R"),
                 streamBytes("mask", "/Type /XObject /Subtype /Image /Width 8 /Height 4 "
                                     "/BitsPerComponent 8 /ColorSpace /DeviceGray /Filter /FlateDecode")});
  Limits bounded;
  bounded.maxDecodedBytes = 64;
  auto limited = open(large, bounded);
  calls = 0;
  try {
    (void)limited.renderPage(0, 1, 1, [&](auto, auto, auto width, auto height, auto components, auto) {
      ++calls;
      return std::vector<std::uint8_t>(width * height * components, 255);
    });
    check(false, "Combined primary/mask sample limit ignored");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::LIMIT && calls == 1, "Mask sample admission did not include primary image");
  }

  Limits basic;
  basic.basicStructureOnly = true;
  try {
    (void)open(masked(std::string(1, char(255)), 1), basic);
    check(false, "Preferred profile accepted a soft mask");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::UNSUPPORTED, "Soft mask compatibility profile category");
  }
  for (const auto *parameters : {"/Matte [1 1 1]", "/SMask 5 0 R"}) {
    try {
      (void)open(masked(std::string(1, char(255)), 1, parameters));
      check(false, "Unsupported preblending or recursive soft mask accepted");
    } catch (const Error &error) {
      check(error.code() == ErrorCode::UNSUPPORTED, "Unsupported soft mask category");
    }
  }
}

void identityTransfer() {
  const auto state = [](const std::string &parameters) {
    return graphicsPdf("/G gs 1 0 0 rg 0 0 20 20 re f", "/ExtGState << /G << /Name /G " + parameters + " >> >>");
  };
  const auto out =
    open(state("/TR /Identity /TR2 /Default /HT /Default /BG2 /Default /UCR2 /Default")).renderPage(0, 5, 5);
  check(pixelColor(out, 2, 2) == Color{255, 0, 0}, "Identity transfer modified the fill");
  check(open(state("/BG << /FunctionType 2 >> /UCR << /FunctionType 2 >>")).renderPage(0, 5, 5).pixels == out.pixels,
        "Print-only ink functions changed RGB output");
  const auto preview = graphicsPdf("/F Do", "/XObject << /F 5 0 R >>",
      {streamBytes("1 0 0 rg 0 0 20 20 re f", "/Type /XObject /Subtype /Form /BBox [0 0 20 20] "
                                             "/OPI << /2.0 << /F (external-preview) >> >>")});
  check(open(preview).renderPage(0, 5, 5).pixels == out.pixels, "Embedded form preview not painted");
  const auto screen = state("/HT << /Type /Halftone /HalftoneType 1 /Frequency 80 /Angle 45 /SpotFunction /Round >>");
  check(open(screen).renderPage(0, 5, 5).pixels == out.pixels, "Print screen modified RGB output");
  try {
    (void)open(state("/TR /Other"));
    check(false, "Unsupported transfer ignored");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::UNSUPPORTED, "Unsupported transfer category");
  }
}

void alignedScans() {
  const std::string pixels{char(255), 0, 0, 0, char(255), 0, 0, 0, char(255), char(255), char(255), 0};
  const auto image = streamBytes(pixels, "/Type /XObject /Subtype /Image /Width 2 /Height 2 "
                                         "/BitsPerComponent 8 /ColorSpace /DeviceRGB");
  // Exercise several column strips, fractional clip edges, a reflected axis
  // and a sample exactly at the boundary between the two source columns.
  const auto page =
    open(graphicsPdf("1.5 0 17 20 re W n -20 0 0 20 20 0 cm /I Do", "/XObject << /I 5 0 R >>", {image}));
  const auto out = page.renderPage(0, 1201, 4);
  for (unsigned y = 0; y < out.height; ++y) {
    for (unsigned x = 0; x < out.width; ++x) {
      Color expected{255, 255, 255};
      if (x >= 90 && x < 1111) {
        if (y < 2) {
          expected = x <= 600 ? Color{0, 255, 0} : Color{255, 0, 0};
        } else {
          expected = x <= 600 ? Color{255, 255, 0} : Color{0, 0, 255};
        }
      }
      check(pixelColor(out, x, y) == expected, "Reflected image or clip across strip boundaries");
    }
  }

  const auto gray = streamBytes(std::string{0, char(255)}, "/Type /XObject /Subtype /Image /Width 2 /Height 1 "
                                                           "/BitsPerComponent 8 /ColorSpace /DeviceGray /Decode [1 0]");
  const auto alpha = open(graphicsPdf("1 0 0 rg 0 0 20 20 re f /G gs 20 0 0 20 0 0 cm /I Do",
                                      "/ExtGState << /G << /ca 0.5 >> >> /XObject << /I 5 0 R >>", {gray}));
  const auto blended = alpha.renderPage(0, 1026, 2);
  check(pixelColor(blended, 512, 0) == Color{255, 128, 128} && pixelColor(blended, 513, 0) == Color{128, 0, 0},
        "Aligned sample decode or alpha compositing");
}

void boundedClipMasks() {
  std::string source;
  for (int i = 0; i < 100; ++i) {
    const auto x = (i % 10) * 2, y = (i / 10) * 2;
    source += "q " + std::to_string(x) + " " + std::to_string(y) + " m " + std::to_string(x + 1) + " " +
              std::to_string(y) + " l " + std::to_string(x) + " " + std::to_string(y + 1) + " l h W n /S sh Q ";
  }
  Limits limits;
  limits.maxWorkUnits = 2000000;
  auto document = open(graphicsPdf(source, "/Shading << /S << /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 20 0] "
                                           "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> "
                                           "/Extend [true true] >> >>"),
                       limits);
  const auto image = document.renderPage(0, 400, 400);
  check(pixelColor(image, 1, 398) != Color{255, 255, 255}, "Small clipped shading disappeared");
  check(pixelColor(image, 30, 390) == Color{255, 255, 255}, "Small clipped shading escaped");

  // Reuse the same path node across a narrow rectangular clip, then restore
  // the wider rectangle. Stale pixels from the first preparation must not leak.
  auto reuse = open(graphicsPdf("q 0 0 m 20 0 l 0 20 l h W n "
                                "q 0 0 4 20 re W n 1 0 0 rg 0 0 20 20 re f Q "
                                "0 0 1 rg 0 0 20 20 re f Q",
                                ""));
  const auto repeated = reuse.renderPage(0, 20, 20);
  check(pixelColor(repeated, 2, 15) == Color{0, 0, 255} && pixelColor(repeated, 10, 15) == Color{0, 0, 255} &&
          pixelColor(repeated, 15, 5) == Color{255, 255, 255},
        "Clip mask reuse region or clearing");

  auto offsetDots = open(graphicsPdf("2 w 1 J [0 2.983] 0.001 d 0 10 m 20 10 l S", ""));
  check(!offsetDots.renderPage(0, 80, 80).pixels.empty(), "Dash phase at a zero-length starting dash");

  auto tinyRemainder = open(graphicsPdf("[2.376 1.584] 0 d 0.1 0.1 m 19.9 10.1 l 19.9 19.9 l 0.1 10.1 l S", ""));
  check(!tinyRemainder.renderPage(0, 80, 80).pixels.empty(), "Dash boundary remainder rejected");
}

void outlineBudget() {
  const auto input = classic({"<< /Type /Catalog /Pages 2 0 R /Outlines 4 0 R >>",
                              "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 50 50] >>",
                              "<< /Type /Page /Parent 2 0 R /Resources << >> >>",
                              "<< /Type /Outlines /First 5 0 R /Last 6 0 R /Count 2 >>",
                              "<< /Title (Group) /Parent 4 0 R /Next 6 0 R >>",
                              "<< /Title (Last) /Parent 4 0 R /Prev 5 0 R /Dest [3 0 R /Fit] >>"});
  check(open(input).outline().size() == 1, "Expected only the local destination");
  Limits limits;
  limits.maxOutlineEntries = 1;
  try {
    (void)open(input, limits);
    check(false, "Invisible outline item bypassed limit");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::LIMIT, "Outline limit category");
  }
}

void content() {
  outlineBudget();
  sharedFontPages();
  denseText();
  expandedImages();
  indexedPaletteSize();
  graphicsPrograms();
  boundedClipMasks();
  const auto packedPage = open(packed(
    [](const std::string &s) {
      return s;
    },
    false));
  const auto green = packedPage.renderPage(0, 50, 40);
  check(green.pixels.at(0) == 0 && green.pixels.at(1) == 255 && green.pixels.at(2) == 0, "Packed page content missing");
  const auto page = open(mixed());
  const auto image = page.renderPage(0, 120, 90);
  const auto pixel = [&](unsigned x, unsigned y) {
    const auto offset = ((89 - y) * 120 + x) * 3;
    return image.pixels.at(offset) * 65536 + image.pixels.at(offset + 1) * 256 + image.pixels.at(offset + 2);
  };
  check(pixel(8, 10) == 255 && pixel(12, 10) == 0xff0000 && pixel(51, 10) == 255, "Form clipping or transform");
  check(pixel(60, 12) == 0x00ff00 && pixel(70, 18) == 0xffff00, "Image and path drawing order");
  check(page.pageText(0).empty(), "Image-only page acquired text");
  try {
    (void)page.pageText(1);
    check(false, "Invalid page index accepted");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::INVALID, "Invalid text index category");
  }
  try {
    auto input = mixed();
    input.replace(input.find("/Block Do"), 9, "/Block sh");
    (void)open(input);
    check(false, "Unknown operator published a partial page");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::UNSUPPORTED, "Unsupported operator category");
  }
  try {
    (void)open(packed(
      [](const std::string &s) {
        return s;
      },
      true));
    check(false, "Missing inflater silently ignored");
  } catch (const Error &error) {
    check(error.code() == ErrorCode::UNSUPPORTED, "Inflater error category");
  }
}
} // namespace

int main() {
  try {
    imageSoftMasks();
    tilingPatterns();
    extendedClipping();
    identityTransfer();
    alignedScans();
    content();
    text();
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
