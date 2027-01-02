// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "content_fixtures.hpp"
#include "hybrid_fixture.hpp"
#include "layered_fixture.hpp"
#include "linearized_fixture.hpp"
#include "reader_pdf/pdf.hpp"
#include <algorithm>
#include <array>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <utility>

namespace {
using namespace reader_pdf;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

template <class Call> void rejects(Call call, ErrorCode code) {
  try {
    call();
  } catch (const Error &error) {
    check(error.code() == code, error.what());

    return;
  }

  throw std::runtime_error("Expected a PDF error");
}

std::string stream(std::string dictionary, const std::string &bytes) {
  return "<< /Length " + std::to_string(bytes.size()) + " " + dictionary + " >>\nstream\n" + bytes + "\nendstream";
}

std::vector<std::uint8_t> pdf(std::string pageExtra = {}, std::string imageExtra = {}, bool gray = false,
                              bool two = false, std::string commands = {}, std::string catalogExtra = {},
                              std::string title = "(Scan)") {
  if (commands.empty()) {
    commands = "q\n72 0 0 72 0 0 cm\n/Im0 Do\nQ\n";
  }

  std::string samples;
  const std::array<std::uint8_t, 12> rgb{255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
  const std::array<std::uint8_t, 4> mono{0, 85, 170, 255};

  if (gray) {
    samples.assign(reinterpret_cast<const char *>(mono.data()), mono.size());
  } else {
    samples.assign(reinterpret_cast<const char *>(rgb.data()), rgb.size());
  }

  std::vector<std::string> objects{
    "<< /Type /Catalog /Pages 2 0 R " + catalogExtra + " >>",
    "<< /Type /Pages /Kids [3 0 R " + std::string(two ? "7 0 R " : "") + "] /Count " + (two ? "2" : "1") +
      " /MediaBox [0 0 72 72] >>",
    "<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Im0 5 0 R >> >> /Contents 4 0 R " + pageExtra + " >>",
    stream("", commands),
    stream("/Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 /ColorSpace /" +
             std::string(gray ? "DeviceGray" : "DeviceRGB") + " " + imageExtra,
           samples),
    "<< /Title " + title + " /Producer (Original tests) >>"};

  if (two) {
    objects.push_back("<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Im0 5 0 R >> >> /Contents 4 0 R >>");
  }

  std::ostringstream text;
  text << "%PDF-1.7\n";
  std::vector<std::size_t> offsets{0};

  for (std::size_t index = 0; index < objects.size(); ++index) {
    offsets.push_back(static_cast<std::size_t>(text.tellp()));
    text << index + 1 << " 0 obj\n" << objects[index] << "\nendobj\n";
  }

  const auto xref = static_cast<std::size_t>(text.tellp());
  text << "xref\n0 " << offsets.size() << "\n0000000000 65535 f \n";

  for (std::size_t index = 1; index < offsets.size(); ++index) {
    text << std::setfill('0') << std::setw(10) << offsets[index] << " 00000 n \n";
  }

  text << "trailer\n<< /Size " << offsets.size() << " /Root 1 0 R /Info 6 0 R >>\nstartxref\n" << xref << "\n%%EOF\n";
  const auto out = text.str();

  return {out.begin(), out.end()};
}

void pixel(const Image &image, std::size_t x, std::size_t y, std::array<unsigned, 3> expected) {
  const auto offset = (y * image.width + x) * 3;

  for (unsigned channel = 0; channel < 3; ++channel) {
    check(image.pixels.at(offset + channel) == expected[channel], "Incorrect RGB sample or orientation");
  }
}

void ordinary() {
  const auto doc = Document::open(pdf({}, {}, false, true));
  check(doc.pages().size() == 2 && doc.title() == "Scan" && doc.pages()[0].widthPoints == 72 &&
          doc.pages()[0].heightPoints == 72,
        "PDF metadata mismatch");
  unsigned admissions{};

  auto image = doc.renderPage(0, 8, 6, {}, [&](std::size_t bytes) {
    ++admissions;
    check(bytes == 144, "RGB byte admission mismatch");
  });
  check(admissions == 1 && image.pixels.size() == 144, "PDF output ownership mismatch");
  pixel(image, 0, 0, {255, 0, 0});
  pixel(image, 7, 0, {0, 255, 0});
  pixel(image, 0, 5, {0, 0, 255});
  pixel(image, 7, 5, {255, 255, 255});

  const auto uneven = doc.renderPage(0, 3, 3);
  pixel(uneven, 0, 0, {255, 0, 0});
  pixel(uneven, 1, 0, {0, 255, 0});
  pixel(uneven, 0, 1, {0, 0, 255});
  pixel(uneven, 1, 1, {255, 255, 255});

  const auto gray = Document::open(pdf({}, {}, true)).renderPage(0, 2, 2);
  pixel(gray, 0, 0, {0, 0, 0});
  pixel(gray, 1, 0, {85, 85, 85});
  pixel(gray, 0, 1, {170, 170, 170});

  const auto fractional =
    Document::open(pdf("/MediaBox [0 0 612.5 792.25]", {}, false, false, "q 612.5 0 0 792.25 0 0 cm /Im0 Do Q"));
  check(fractional.pages()[0].widthPoints == 612.5 && fractional.pages()[0].heightPoints == 792.25,
        "An adjacent real coordinate must not be read as a reference generation");

  const auto unicode = Document::open(pdf({}, {}, false, false, {}, {}, "<FEFF03A9D83DDE42>"));
  check(unicode.title() == "\xce\xa9\xf0\x9f\x99\x82", "Unicode Title mismatch");

  const auto controls = Document::open(pdf({}, {}, false, false, {}, {}, "<FEFF000A0041000900420085004300000044>"));
  check(controls.title() == "A B C", "Metadata controls must collapse and NUL must terminate");
  const auto ascii = Document::open(pdf({}, {}, false, false, {}, {}, "( A\\n\\tB )"));
  check(ascii.title() == "A B", "ASCII metadata whitespace must collapse");

  const auto compact = Document::open(pdf({}, {}, false, false, "q % retained comment\n72 0 0 72 0 0 cm /Im#30 Do Q"));
  pixel(compact.renderPage(0, 2, 2), 1, 0, {0, 255, 0});
}

void rotations() {
  for (const auto angle : {0, 90, 180, 270, -90}) {
    const auto doc = Document::open(pdf("/Rotate " + std::to_string(angle)));
    const auto image = doc.renderPage(0, 2, 2);
    const auto normalized = (angle + 360) % 360;

    switch (normalized) {
    case 0:
      pixel(image, 0, 0, {255, 0, 0});
      break;
    case 90:
      pixel(image, 0, 0, {0, 0, 255});
      break;
    case 180:
      pixel(image, 0, 0, {255, 255, 255});
      break;
    case 270:
      pixel(image, 0, 0, {0, 255, 0});
      break;
    }
  }

  check(Document::open(pdf("/CropBox [0 0 72 72]")).pages().size() == 1, "Equal CropBox should be admitted");
}

void profile() {
  for (const auto &extra : {"/Annots [<< /Subtype /Text >>]", "/Group << /S /Unknown >>", "/UserUnit 2", "/Dur 5"}) {
    rejects(
      [&] {
        Document::open(pdf(extra));
      },
      ErrorCode::UNSUPPORTED);
  }

  const auto isolated = pdf("/Group << /S /Transparency /I true /CS /DeviceRGB >>");
  pixel(Document::open(isolated).renderPage(0, 2, 2), 1, 0, {0, 255, 0});
  Limits basic;
  basic.basicStructureOnly = true;
  rejects(
    [&] {
      Document::open(isolated, basic);
    },
    ErrorCode::UNSUPPORTED);
  for (const auto *group :
       {"/Group << /S /Transparency /K true >>", "/Group << /S /Transparency /I true /CS /DeviceCMYK >>"}) {
    rejects(
      [&] {
        Document::open(pdf(group));
      },
      ErrorCode::UNSUPPORTED);
  }

  const auto smooth = Document::open(pdf({}, "/Interpolate true")).renderPage(0, 3, 3);
  pixel(smooth, 0, 0, {255, 0, 0});
  pixel(smooth, 1, 0, {128, 128, 0});
  pixel(smooth, 1, 1, {128, 128, 128});
  pixel(smooth, 2, 2, {255, 255, 255});
  pixel(Document::open(pdf({}, "/Interpolate false")).renderPage(0, 3, 3), 1, 1, {255, 255, 255});
  rejects(
    [] {
      Document::open(pdf({}, "/Interpolate 1"));
    },
    ErrorCode::INVALID);

  for (const auto &extra : {"/SMask 4 0 R", "/Mask [0 0]", "/OC 4 0 R"}) {
    rejects(
      [&] {
        Document::open(pdf({}, extra));
      },
      ErrorCode::UNSUPPORTED);
  }

  rejects(
    [] {
      Document::open(pdf({}, "/Decode [1 0]"));
    },
    ErrorCode::INVALID);
  const auto jpx = Document::open(pdf({}, "/Filter /JPXDecode"));
  rejects(
    [&] {
      (void)jpx.renderPage(0, 4, 4);
    },
    ErrorCode::UNSUPPORTED);

  rejects(
    [] {
      Document::open(pdf({}, {}, false, false, "q 72 0 0 72 0 0 cm /Im0 Do Q 0 0 m"));
    },
    ErrorCode::UNSUPPORTED);
  const auto partial = Document::open(pdf({}, {}, false, false, "q 36 0 0 72 0 0 cm /Im0 Do Q"));
  const auto painted = partial.renderPage(0, 4, 2);
  pixel(painted, 0, 0, {255, 0, 0});
  pixel(painted, 1, 0, {0, 255, 0});
  pixel(painted, 2, 0, {255, 255, 255});

  const auto cropped = Document::open(pdf("/CropBox [0 0 36 36]"));
  check(cropped.pages()[0].widthPoints == 36 && cropped.pages()[0].heightPoints == 36, "Visible box mismatch");
  pixel(cropped.renderPage(0, 2, 2), 0, 0, {0, 0, 255});
  rejects(
    [] {
      Document::open(pdf({}, {}, false, false, {}, "/Outlines 3 0 R"));
    },
    ErrorCode::UNSUPPORTED);

  rejects(
    [] {
      Document::open(pdf({}, {}, false, false, "q BT /F1 12 Tf (Hello) Tj ET Q"));
    },
    ErrorCode::UNSUPPORTED);
  rejects(
    [] {
      Document::open(pdf({}, {}, false, false, "q 72 0 0 72 0 0 cm 0 0 m Q"));
    },
    ErrorCode::UNSUPPORTED);

  auto bad = pdf();
  const std::string from = "/Width 2", to = "/Width 3";
  const auto start = std::search(bad.begin(), bad.end(), from.begin(), from.end());
  std::copy(to.begin(), to.end(), start);
  rejects(
    [&] {
      Document::open(bad);
    },
    ErrorCode::INVALID);
}

void linearizedClassification() {
  const auto open = [](const std::string &source, Limits limits = {}, std::stop_token stop = {}) {
    return Document::open({source.begin(), source.end()}, limits, stop);
  };
  const auto reject = [&](std::string source, ErrorCode error) {
    rejects(
      [&] {
        open(source);
      },
      error);
  };
  const auto replace = [](std::string source, const std::string &old, const std::string &value) {
    const auto at = source.find(old);
    check(at != std::string::npos && old.size() == value.size(), "Invalid structural test replacement");
    source.replace(at, old.size(), value);

    return source;
  };
  const auto linearized = reader_pdf::test::linearizedPdf();
  pixel(open(replace(linearized, "/Linearized 1.0", "/Linearized 1.1")).renderPage(0, 2, 2), 0, 0, {255, 0, 0});
  const auto document = open(linearized);
  check(document.pages().size() == 1, "Classic linearized page count changed");
  pixel(document.renderPage(0, 2, 2), 0, 0, {255, 0, 0});
  pixel(open(reader_pdf::test::linearizedPdf(true)).renderPage(0, 2, 2), 0, 0, {255, 0, 0});

  // A later incremental revision retains the earlier linearization length and
  // reaches the first-page section through its ordinary backward Prev pointer.
  const auto previous = std::stoull(linearized.substr(linearized.rfind("startxref\n") + 10));
  auto revised = linearized;
  const auto updated = revised.size();
  revised += "8 0 obj\n<< /Title (Updated linearized) >>\nendobj\n";
  const auto nextIndex = revised.size();
  std::ostringstream revision;
  revision << "xref\n8 1\n"
           << std::setfill('0') << std::setw(10) << updated << " 00000 n \n"
           << "trailer\n<< /Size 9 /Info 8 0 R /Prev " << previous << " >>\nstartxref\n"
           << nextIndex << "\n%%EOF\n";
  revised += revision.str();
  check(open(revised).title() == "Updated linearized", "Incremental linearized metadata lost");
  pixel(open(revised).renderPage(0, 2, 2), 0, 0, {255, 0, 0});

  Limits conservative;
  conservative.basicStructureOnly = true;
  rejects(
    [&] {
      open(linearized, conservative);
    },
    ErrorCode::UNSUPPORTED);
  reject(replace(linearized, "/Linearized 1", "/Linearized 2"), ErrorCode::INVALID);
  reject(replace(linearized, "/Linearized 1", "/Disguised  1"), ErrorCode::INVALID);
  const auto lengthAt = linearized.find("/L ") + 3;
  reject(replace(linearized, linearized.substr(lengthAt, 10), "0000000001"), ErrorCode::INVALID);

  const auto rowsAt = linearized.find("0000000000 65535 f \n") + 20;
  const auto objectOffset = linearized.substr(rowsAt, 10);
  const auto wrongObject = linearized.substr(rowsAt + 20, 10);
  auto misdirected = linearized;
  misdirected.replace(rowsAt, 10, wrongObject);
  reject(misdirected, ErrorCode::INVALID);
  reject(replace(linearized, "1 0 obj", "9 0 obj"), ErrorCode::INVALID);
  reject(replace(linearized, "1 0 obj", "1 1 obj"), ErrorCode::INVALID);
  reject(replace(linearized, objectOffset + " 00000 n ", "0000000000 00000 n "), ErrorCode::INVALID);
  reject(replace(linearized, objectOffset + " 00000 n ", "9999999999 00000 n "), ErrorCode::INVALID);
  reject(replace(linearized, objectOffset + " 00000 n ", objectOffset + " 65536 n "), ErrorCode::INVALID);
  // A row in the original revision cannot select an object appended after
  // its declared length, even when the appended object has a matching header.
  auto escaped = linearized;
  const auto escapedCatalog = escaped.size();
  escaped += "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n";
  const auto escapedIndex = escaped.size();
  escaped += "xref\n0 1\n0000000000 65535 f \ntrailer\n<< /Size 8 /Prev " + std::to_string(previous) +
             " >>\nstartxref\n" + std::to_string(escapedIndex) + "\n%%EOF\n";
  std::ostringstream escapedRow;
  escapedRow << std::setfill('0') << std::setw(10) << escapedCatalog;
  escaped.replace(rowsAt, 10, escapedRow.str());
  reject(escaped, ErrorCode::INVALID);

  // The main section of a linearized file is not another first-page section.
  // It cannot gain permission to point forward by following the first one.
  auto extraForward = linearized;
  const auto main = std::stoull(extraForward.substr(extraForward.find("/Prev ") + 6, 10));
  const auto mainTrailer = extraForward.find("trailer\n<<", main);
  const auto insertion = extraForward.find(" >>", mainTrailer);
  extraForward.insert(insertion, " /Prev 0000000000");
  const auto extraIndex = extraForward.size();
  extraForward += "xref\n0 1\n0000000000 65535 f \ntrailer\n<< /Size 8 /Root 1 0 R >>\nstartxref\n" +
                  std::to_string(previous) + "\n%%EOF\n";
  std::ostringstream extraOffset, extraLength;
  extraOffset << std::setfill('0') << std::setw(10) << extraIndex;
  extraLength << std::setfill('0') << std::setw(10) << extraForward.size();
  extraForward.replace(extraForward.find("/Prev ", mainTrailer) + 6, 10, extraOffset.str());
  extraForward.replace(lengthAt, 10, extraLength.str());
  reject(extraForward, ErrorCode::INVALID);

  const auto prevAt = linearized.find("/Prev ") + 6;
  reject(replace(linearized, linearized.substr(prevAt, 10), "0000000000"), ErrorCode::INVALID);
  reject(replace(linearized, linearized.substr(prevAt, 10), "9999999999"), ErrorCode::INVALID);
  reject(replace(linearized, "/Prev ", "/Past "), ErrorCode::INVALID);

  // The text of a marker inside an ordinary PDF cannot legitimize forward rows.
  auto ordinary = pdf({}, {}, false, false, {}, {}, "(contains /Linearized 1)");
  std::string source(ordinary.begin(), ordinary.end());
  const auto row = source.find("0000000000 65535 f \n") + 20;
  std::ostringstream forward;
  forward << std::setfill('0') << std::setw(10) << source.find("xref\n") + 10;
  source.replace(row, 10, forward.str());
  reject(source, ErrorCode::INVALID);

  Limits limits;
  limits.maxWorkUnits = 20;
  rejects(
    [&] {
      open(linearized, limits);
    },
    ErrorCode::LIMIT);
  limits = {};
  limits.maxSyntaxBytes = 32;
  rejects(
    [&] {
      open(linearized, limits);
    },
    ErrorCode::LIMIT);
  limits = {};
  limits.maxObjects = 2;
  rejects(
    [&] {
      open(linearized, limits);
    },
    ErrorCode::LIMIT);
  std::stop_source stop;
  stop.request_stop();
  rejects(
    [&] {
      open(linearized, {}, stop.get_token());
    },
    ErrorCode::CANCELLED);
}

void inertMetadata() {
  const auto withCatalog = [](const std::string &fields) {
    return pdf({}, {}, false, false, {}, fields);
  };
  Limits basic;
  basic.basicStructureOnly = true;

  for (const auto extra :
       {"/StructTreeRoot << /Type /StructTreeRoot /K [] >>", "/Threads []", "/JT << >>", "/Collection << >>",
        "/PieceInfo << >>", "/CREO_AlternateDocSize [72 72]", "/ITXT (source metadata)"}) {
    const auto input = withCatalog(extra);
    const auto doc = Document::open(input);
    pixel(doc.renderPage(0, 2, 2), 0, 0, {255, 0, 0});
    rejects(
      [&] {
        Document::open(input, basic);
      },
      ErrorCode::UNSUPPORTED);
  }

  for (const auto extra :
       {"/PieceInfo << >> /ID (page-id)", "/QITE_pageid (page-id)", "/ITXT << >> /Margins [0 0 0 0] /B []"}) {
    const auto input = pdf(extra);
    check(Document::open(input).pages().size() == 1, "Inert page metadata changed the page tree");
    rejects(
      [&] {
        Document::open(input, basic);
      },
      ErrorCode::UNSUPPORTED);
  }

  for (const auto opening : {"/OpenAction [3 0 R /FitH null]", "/OpenAction << /S /GoTo /D [3 0 R /XYZ null null 1] >>",
                             "/Dests << /Start [3 0 R /Fit] >> /OpenAction (Start)"}) {
    const auto input = withCatalog(opening);
    pixel(Document::open(input).renderPage(0, 2, 2), 0, 0, {255, 0, 0});
    rejects(
      [&] {
        Document::open(input, basic);
      },
      ErrorCode::UNSUPPORTED);
  }

  for (const auto opening :
       {"/OpenAction << /S /JavaScript /JS (throw 1) >>", "/OpenAction << /S /URI /URI (https://example.invalid) >>",
        "/OpenAction << /S /GoTo /D [3 0 R /Fit] /Next << /S /JavaScript >> >>", "/OpenAction [2 0 R /Fit]"}) {
    rejects(
      [&] {
        Document::open(withCatalog(opening));
      },
      ErrorCode::UNSUPPORTED);
  }

  rejects(
    [&] {
      Document::open(withCatalog("/OpenAction (Missing)"));
    },
    ErrorCode::INVALID);
}

void hybridStructure() {
  const auto open = [](const std::string &source, Limits limits = {}) {
    return Document::open({source.begin(), source.end()}, limits);
  };
  for (const bool linearized : {false, true}) {
    for (const bool updated : {false, true}) {
      const auto bytes = reader_pdf::test::hybridPdf(linearized, updated);
      const auto document = open(bytes);
      check(document.pages().size() == 1, "Hybrid page count changed");
      pixel(document.renderPage(0, 1, 1), 0, 0,
            updated ? std::array<unsigned, 3>{255, 0, 0} : std::array<unsigned, 3>{0, 0, 255});
      const auto index = IndexedDocument::open({bytes.begin(), bytes.end()});
      check(index.renderPage(0, 1, 1).pixels == document.renderPage(0, 1, 1).pixels, "Hybrid indexed render changed");
      Limits basic;
      basic.basicStructureOnly = true;
      rejects(
        [&] {
          open(bytes, basic);
        },
        ErrorCode::UNSUPPORTED);
    }
  }

  auto bad = reader_pdf::test::hybridPdf();
  bad.replace(bad.find("/XRefStm ") + 9, 10, "0000000000");
  rejects(
    [&] {
      open(bad);
    },
    ErrorCode::INVALID);
  bad = reader_pdf::test::hybridPdf();
  const auto table = std::stoull(bad.substr(bad.rfind("startxref\n") + 10));
  std::ostringstream ownTable;
  ownTable << std::setfill('0') << std::setw(10) << table;
  bad.replace(bad.find("/XRefStm ") + 9, 10, ownTable.str());
  rejects(
    [&] {
      open(bad);
    },
    ErrorCode::INVALID);
}

void layeredStructure() {
  const auto input = reader_pdf::test::layeredPdf();
  const auto open = [](const std::string &source, Limits limits = {}, std::stop_token stop = {}) {
    return Document::open({source.begin(), source.end()}, limits, stop);
  };
  const auto doc = open(input);
  check(doc.pages().size() == 1, "Split index lost the page tree");
  pixel(doc.renderPage(0, 1, 1), 0, 0, {0, 0, 255});
  auto cyclic = input;
  cyclic.replace(cyclic.find("/Prev ") + 6, 10, "0000000089");
  rejects(
    [&] {
      open(cyclic);
    },
    ErrorCode::INVALID);
  auto wrongLength = input;
  wrongLength.replace(wrongLength.find("/L ") + 3, 10, "0000000001");
  rejects(
    [&] {
      open(wrongLength);
    },
    ErrorCode::INVALID);
  Limits limits;
  limits.maxDepth = 1;
  rejects(
    [&] {
      open(input, limits);
    },
    ErrorCode::LIMIT);
  limits = {};
  limits.maxWorkUnits = 100;
  rejects(
    [&] {
      open(input, limits);
    },
    ErrorCode::LIMIT);
  std::stop_source stop;
  stop.request_stop();
  rejects(
    [&] {
      open(input, {}, stop.get_token());
    },
    ErrorCode::CANCELLED);

  auto classic = pdf();
  std::string revision(classic.begin(), classic.end());
  const auto locator = revision.rfind("startxref\n") + 10;
  const auto previous = std::stoull(revision.substr(locator));
  const auto object = revision.size();
  revision += "6 0 obj\n<< /Title (Updated) >>\nendobj\n";
  const auto latest = revision.size();
  std::ostringstream xref;
  xref << "xref\n6 1\n"
       << std::setfill('0') << std::setw(10) << object << " 00000 n \n"
       << "trailer\n<< /Size 7 /Info 6 0 R /Prev " << previous << " >>\nstartxref\n"
       << latest << "\n%%EOF\n";
  revision += xref.str();
  check(open(revision).title() == "Updated", "Latest revision did not override the prior info object");
  pixel(open(revision).renderPage(0, 2, 2), 0, 0, {255, 0, 0});

  auto freed = std::string(classic.begin(), classic.end());
  const auto freeIndex = freed.size();
  freed += "xref\n1 1\n0000000000 00001 f \ntrailer\n<< /Size 7 /Root 1 0 R /Prev " + std::to_string(previous) +
           " >>\nstartxref\n" + std::to_string(freeIndex) + "\n%%EOF\n";
  rejects(
    [&] {
      open(freed);
    },
    ErrorCode::INVALID);
  auto loop = revision;
  const auto prevAt = loop.rfind("/Prev ") + 6;
  loop.replace(prevAt, std::to_string(previous).size(), std::to_string(latest));
  rejects(
    [&] {
      open(loop);
    },
    ErrorCode::INVALID);

  check(Document::open(pdf("/Annots []")).pages().size() == 1, "Empty annotations must be inert");

  Limits basic;
  basic.basicStructureOnly = true;
  rejects(
    [&] {
      open(input, basic);
    },
    ErrorCode::UNSUPPORTED);
  rejects(
    [&] {
      open(revision, basic);
    },
    ErrorCode::UNSUPPORTED);
  rejects(
    [&] {
      Document::open(pdf("/Annots []"), basic);
    },
    ErrorCode::UNSUPPORTED);
  const auto labels = reader_pdf::test::classic({"<< /Type /Catalog /Pages 2 0 R /PageLabels << /Nums [] >> >>",
                                                 "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 20 20] >>",
                                                 "<< /Type /Page /Parent 2 0 R >>"});
  check(open(labels).pages().size() == 1, "Extended profile lost page labels");
  rejects(
    [&] {
      open(labels, basic);
    },
    ErrorCode::UNSUPPORTED);
  const auto symbols = Document::open(pdf({}, {}, false, false, {}, {}, "<8092A0>"));
  check(symbols.title() == "\xe2\x80\xa2\xe2\x84\xa2\xe2\x82\xac", "PDFDocEncoding symbols changed");
}

void destinationsAndMetadata() {
  using reader_pdf::test::classic;
  const auto make = [](const std::string &nameTree, const std::string &destination) {
    return classic(
      {"<< /Type /Catalog /Pages 2 0 R /Names << /Dests 4 0 R >> /Outlines 6 0 R >>",
       "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
       "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << >> "
       "/Annots [<< /Subtype /Link /Border [0 0 0] /Rect [0 0 10 10] /A << /S /URI /URI (https://example.test/) >> >>] "
       "/Thumb 9 0 R /StructParents 0 >>",
       nameTree, "<< /Names [(opening) << /D [3 0 R /Fit] >>] /Limits [(opening) (opening)] >>",
       "<< /Type /Outlines /First 7 0 R /Last 7 0 R /Count 1 >>",
       "<< /Title (Opening) /Parent 6 0 R /Dest " + destination + " >>", "<< >>",
       "<< /Type /XObject /Subtype /Image >>"});
  };
  auto input = make("<< /Kids [5 0 R] >>", "(opening)");
  const auto open = [](const std::string &source, Limits limits = {}, const Inflate &inflate = {}) {
    return Document::open({source.begin(), source.end()}, limits, {}, inflate);
  };
  const auto doc = open(input);
  check(doc.outline().size() == 1 && doc.outline()[0].title == "Opening" && doc.outline()[0].page == 0,
        "Named outline destination or inert link metadata changed");
  rejects(
    [&] {
      open(make("<< /Kids [4 0 R] >>", "(opening)"));
    },
    ErrorCode::INVALID);
  rejects(
    [&] {
      open(make("<< /Kids [5 0 R] >>", "(absent)"));
    },
    ErrorCode::INVALID);
  rejects(
    [&] {
      open(make("<< /Names [(opening)] >>", "(opening)"));
    },
    ErrorCode::INVALID);
}

void packedRevisions() {
  const auto input = reader_pdf::test::packed(
    [](const std::string &bytes) {
      return bytes;
    },
    false);
  const auto open = [](const std::string &source, std::stop_token stop = {}, const Inflate &inflate = {}) {
    return Document::open({source.begin(), source.end()}, {}, stop, inflate);
  };
  auto doc = open(input);
  pixel(doc.renderPage(0, 1, 1), 0, 0, {0, 255, 0});
  auto wrongSlot = input;
  const auto payload = wrongSlot.rfind("\nstream\n") + 8;
  wrongSlot[payload + 3 * 7 + 6] = 1;
  rejects(
    [&] {
      open(wrongSlot);
    },
    ErrorCode::INVALID);

  std::string updated = input;
  const auto pageOffset = updated.size();
  updated += "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 60 40] /Resources << >> >>\nendobj\n";
  const auto xrefOffset = updated.size();
  const auto previous = std::stoull(input.substr(input.rfind("startxref\n") + 10));
  std::ostringstream table;
  table << "xref\n3 1\n"
        << std::setfill('0') << std::setw(10) << pageOffset << " 00000 n \n"
        << "trailer\n<< /Size 7 /Root 1 0 R /Prev " << previous << " >>\nstartxref\n"
        << xrefOffset << "\n%%EOF\n";
  updated += table.str();
  doc = open(updated);
  check(doc.pages()[0].widthPoints == 60, "A new direct object did not replace an older packed object");
  pixel(doc.renderPage(0, 1, 1), 0, 0, {255, 255, 255});

  const auto filtered = reader_pdf::test::packed(
    [](const std::string &bytes) {
      return bytes;
    },
    true);
  unsigned calls{};
  Inflate failing = [&](auto bytes, std::size_t, std::stop_token) {
    if (++calls == 2) {
      throw std::logic_error("Packed stream callback");
    }
    return std::vector<std::uint8_t>(bytes.begin(), bytes.end());
  };
  bool propagated{};
  try {
    open(filtered, {}, failing);
  } catch (const std::logic_error &) {
    propagated = true;
  }
  check(propagated && calls == 2, "Packed stream callback failure was not propagated");
  std::stop_source stop;
  Inflate cancelling = [&](auto bytes, std::size_t, std::stop_token) {
    stop.request_stop();
    return std::vector<std::uint8_t>(bytes.begin(), bytes.end());
  };
  rejects(
    [&] {
      open(filtered, stop.get_token(), cancelling);
    },
    ErrorCode::CANCELLED);
}

void limitsAndCallbacks() {
  auto limits = Limits{};
  limits.maxFileBytes = 1;
  rejects(
    [&] {
      Document::open(pdf(), limits);
    },
    ErrorCode::LIMIT);
  limits = {};
  limits.maxPages = 1;
  rejects(
    [&] {
      Document::open(pdf({}, {}, false, true), limits);
    },
    ErrorCode::LIMIT);
  limits = {};
  limits.maxSyntaxBytes = 32;
  rejects(
    [&] {
      Document::open(pdf(), limits);
    },
    ErrorCode::LIMIT);
  limits = {};
  limits.maxSyntaxBytes = 64 * 1024;
  check(Document::open(pdf(), limits).title() == "Scan", "Short title should fit the syntax budget");
  for (const auto &title : {"(" + std::string(20000, 'A') + ")", "<" + std::string(40000, '4') + ">"}) {
    rejects(
      [&] {
        Document::open(pdf({}, {}, false, false, {}, {}, title), limits);
      },
      ErrorCode::LIMIT);
  }

  limits = {};
  limits.maxDepth = 1;
  rejects(
    [&] {
      Document::open(pdf(), limits);
    },
    ErrorCode::LIMIT);
  limits = {};
  limits.maxDecodedBytes = 11;
  rejects(
    [&] {
      Document::open(pdf(), limits);
    },
    ErrorCode::LIMIT);

  std::stop_source stop;
  stop.request_stop();
  rejects(
    [&] {
      Document::open(pdf(), {}, stop.get_token());
    },
    ErrorCode::CANCELLED);
  const auto doc = Document::open(pdf());
  rejects(
    [&] {
      doc.renderPage(0, 2, 2, {}, {}, stop.get_token());
    },
    ErrorCode::CANCELLED);
  rejects(
    [&] {
      doc.renderPage(9, 2, 2);
    },
    ErrorCode::INVALID);
  rejects(
    [&] {
      doc.renderPage(0, 0, 2);
    },
    ErrorCode::LIMIT);
  rejects(
    [&] {
      doc.renderPage(0, std::numeric_limits<std::size_t>::max(), 2);
    },
    ErrorCode::LIMIT);
  limits = {};
  limits.maxDepth = 257;
  rejects(
    [&] {
      Document::open(pdf(), limits);
    },
    ErrorCode::LIMIT);

  bool propagated = false;
  try {
    doc.renderPage(0, 2, 2, {}, [](std::size_t) {
      throw std::logic_error("admission");
    });
  } catch (const std::logic_error &) {
    propagated = true;
  }
  check(propagated, "Pixel admission exception must propagate");
  std::stop_source afterAdmission;
  rejects(
    [&] {
      doc.renderPage(
        0, 2, 2, {},
        [&](std::size_t) {
          afterAdmission.request_stop();
        },
        afterAdmission.get_token());
    },
    ErrorCode::CANCELLED);

  auto mutableDoc = Document::open(pdf());
  auto output = mutableDoc.renderPage(0, 2, 2, {}, [&](std::size_t) {
    mutableDoc = Document::open(pdf({}, {}, true));
  });
  pixel(output, 0, 0, {255, 0, 0});
  pixel(mutableDoc.renderPage(0, 2, 2), 0, 0, {0, 0, 0});
}

void decodersAndConcurrency() {
  for (const auto &[filter, encoding] :
       {std::pair{"/DCTDecode", ImageEncoding::JPEG}, std::pair{"/FlateDecode", ImageEncoding::FLATE}}) {
    const auto doc = Document::open(pdf({}, "/Filter " + std::string(filter)));
    unsigned admitted{};
    rejects(
      [&] {
        doc.renderPage(0, 2, 2, {}, [&](std::size_t) {
          ++admitted;
        });
      },
      ErrorCode::UNSUPPORTED);
    check(admitted == 0, "Missing decoder must precede pixel admission");
    DecodeImage decode = [&](auto input, ImageEncoding got, std::size_t w, std::size_t h, unsigned c, std::stop_token) {
      check(got == encoding && input.size() == 12 && w == 2 && h == 2 && c == 3, "Decoder call contract mismatch");

      return std::vector<std::uint8_t>(input.begin(), input.end());
    };
    bool decoded{};
    DecodeImage forbidden = [&](auto, auto, auto, auto, auto, auto) {
      decoded = true;
      return std::vector<std::uint8_t>{};
    };
    bool thrown{};
    try {
      doc.renderPage(0, 2, 2, forbidden, [](std::size_t) {
        throw std::logic_error("denied");
      });
    } catch (const std::logic_error &) {
      thrown = true;
    }
    check(thrown && !decoded, "Rejected admission must precede decoding");
    pixel(doc.renderPage(0, 2, 2, decode), 0, 0, {255, 0, 0});
    Limits exact;
    exact.maxWorkUnits = 4096;
    auto bounded = Document::open(pdf({}, "/Filter " + std::string(filter)), exact);
    pixel(bounded.renderPage(0, 64, 64, decode), 0, 0, {255, 0, 0});
    rejects(
      [&] {
        bounded.renderPage(0, 65, 64, decode);
      },
      ErrorCode::LIMIT);
    const auto repeated = pdf({}, "/Filter " + std::string(filter), false, false, "72 0 0 72 0 0 cm /Im0 Do /Im0 Do");
    exact.maxDecodedBytes = 24;
    pixel(Document::open(repeated, exact).renderPage(0, 2, 2, decode), 0, 0, {255, 0, 0});
    --exact.maxDecodedBytes;
    const auto overBudget = Document::open(repeated, exact);
    rejects(
      [&] {
        overBudget.renderPage(0, 2, 2, decode);
      },
      ErrorCode::LIMIT);
    DecodeImage wrong = [](auto, auto, auto, auto, auto, auto) {
      return std::vector<std::uint8_t>{};
    };
    rejects(
      [&] {
        doc.renderPage(0, 2, 2, wrong, [&](std::size_t) {
          ++admitted;
        });
      },
      ErrorCode::INVALID);
    check(admitted == 1, "Decoder failure must follow one successful pixel admission");
  }

  const auto doc = Document::open(pdf());
  auto left = std::async(std::launch::async, [&] {
    return doc.renderPage(0, 31, 17);
  });
  auto right = std::async(std::launch::async, [&] {
    return doc.renderPage(0, 31, 17);
  });
  check(left.get().pixels == right.get().pixels, "Independent concurrent rendering differs");
  Image escaped;

  {
    auto owner = Document::open(pdf());
    escaped = owner.renderPage(0, 2, 2);
  }

  pixel(escaped, 0, 1, {0, 0, 255});
}
} // namespace

int main() {
  try {
    ordinary();
    rotations();
    profile();
    linearizedClassification();
    layeredStructure();
    hybridStructure();
    inertMetadata();
    destinationsAndMetadata();
    packedRevisions();
    limitsAndCallbacks();
    decodersAndConcurrency();
    std::cout << "Passed standalone PDF core contracts.\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << "\n";

    return 1;
  }

  return 0;
}
