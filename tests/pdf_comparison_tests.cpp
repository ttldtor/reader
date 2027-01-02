// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../libs/pdf/tests/content_fixtures.hpp"
#include "../libs/pdf/tests/linearized_fixture.hpp"
#include "../src/render/scan_jpeg.hpp"
#include "../src/render/scan_jpx.hpp"
#include "pdf_fixtures.hpp"
#include "pdf_scan_fixtures.hpp"
#include "reader/image.hpp"
#include "reader/pdf.hpp"
#include <miniz.h>
#include <reader_pdf/pdf.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <stop_token>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using namespace reader;
using Clock = std::chrono::steady_clock;

void require(bool condition, std::string_view message) {
  if (!condition) {
    throw std::runtime_error(std::string(message));
  }
}

template <class F> void rejects(F operation, ErrorCode expected, std::string_view message) {
  try {
    operation();
  } catch (const ReaderError &error) {
    require(error.code == expected, message);

    return;
  }

  throw std::runtime_error(std::string(message));
}

class Fixtures final {
public:
  Fixtures()
      : root_(fs::temp_directory_path() /
              ("reader-pdf-comparison-" + std::to_string(Clock::now().time_since_epoch().count()))) {
    require(fs::create_directory(root_), "Cannot create a private fixture directory");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root_.parent_path() == fs::temp_directory_path() &&
        root_.filename().string().starts_with("reader-pdf-comparison-")) {
      fs::remove_all(root_, ignored);
    }
  }

  fs::path write(std::string_view name, const std::string &bytes) const {
    const auto path = root_ / name;
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    require(static_cast<bool>(out), "Cannot write PDF fixture");

    return path;
  }

private:
  fs::path root_;
};

std::shared_ptr<const RgbImage> render(const PageSource &source, std::size_t page, std::stop_token stop = {}) {
  unsigned calls{};
  std::size_t admitted{};
  auto pixels = source.renderPage(
    page, {},
    [&](std::size_t bytes) {
      ++calls;
      admitted = bytes;
    },
    stop);
  require(calls == 1 && pixels && admitted == pixels->pixels.size(), "RGB admission contract changed");
  require(pixels->size.width > 0 && pixels->size.height > 0 &&
            pixels->pixels.size() == static_cast<std::size_t>(pixels->size.width) * pixels->size.height * 3,
          "Invalid owning RGB buffer");

  return pixels;
}

struct Differences {
  unsigned maximum{};
  double mean{};
  std::size_t changed{};
};

Differences differences(const RgbImage &reference, const RgbImage &actual) {
  require(reference.size.width == actual.size.width && reference.size.height == actual.size.height &&
            reference.pixels.size() == actual.pixels.size(),
          "PDF raster dimensions differ");
  Differences result;
  std::uint64_t total{};

  for (std::size_t index = 0; index < reference.pixels.size(); ++index) {
    const auto value = static_cast<unsigned>(
      std::abs(static_cast<int>(reference.pixels[index]) - static_cast<int>(actual.pixels[index])));
    result.maximum = std::max(result.maximum, value);
    result.changed += value != 0;
    total += value;
  }

  result.mean = static_cast<double>(total) / reference.pixels.size();

  return result;
}

void metadata(const PageSource &reference, const PageSource &actual) {
  require(reference.sourcePath() == actual.sourcePath() && reference.format() == BookFormat::PDF &&
            actual.format() == BookFormat::PDF && reference.title() == actual.title(),
          "PDF metadata changed");
  require(reference.fingerprint() == actual.fingerprint(), "PDF saved-position fingerprint changed");
  require(reference.pages().size() == actual.pages().size(), "PDF page count changed");

  for (std::size_t index = 0; index < reference.pages().size(); ++index) {
    require(reference.pages()[index].id == actual.pages()[index].id &&
              reference.pages()[index].encodedBytes == actual.pages()[index].encodedBytes,
            "PDF page identity changed");
  }

  require(reference.outline().size() == actual.outline().size(), "PDF outline size changed");

  for (std::size_t index = 0; index < reference.outline().size(); ++index) {
    const auto &left = reference.outline()[index];
    const auto &right = actual.outline()[index];
    require(left.title == right.title && left.page == right.page && left.depth == right.depth,
            "PDF outline destination changed");
  }
}

enum class Comparison {
  EXACT,
  UNIFORM,
  CORNERS,
  ROTATED,
  TEXT,
  REPORT
};

void compare(const fs::path &path, PdfEngine candidate, int dpi, Comparison policy) {
  PdfOptions options;
  options.dpi = dpi;
  const auto begin = Clock::now();
  auto reference = openPdf(path, options);
  const auto afterReferenceOpen = Clock::now();
  options.engine = candidate;
  auto actual = openPdf(path, options);
  const auto afterActualOpen = Clock::now();
  metadata(*reference, *actual);
  std::cout << "open dpi=" << dpi << " pages=" << reference->pages().size() << " pdfium_us="
            << std::chrono::duration_cast<std::chrono::microseconds>(afterReferenceOpen - begin).count()
            << " candidate_us="
            << std::chrono::duration_cast<std::chrono::microseconds>(afterActualOpen - afterReferenceOpen).count()
            << "\n";

  for (std::size_t page = 0; page < reference->pages().size(); ++page) {
    const auto referenceStart = Clock::now();
    auto left = render(*reference, page);
    const auto actualStart = Clock::now();
    auto right = render(*actual, page);
    const auto end = Clock::now();
    const auto diff = differences(*left, *right);
    std::cout << "page=" << page + 1 << " rgb=" << left->size.width << "x" << left->size.height
              << " bytes=" << left->pixels.size() << " max=" << diff.maximum << " mean=" << diff.mean
              << " changed_channels=" << diff.changed << " pdfium_us="
              << std::chrono::duration_cast<std::chrono::microseconds>(actualStart - referenceStart).count()
              << " candidate_us=" << std::chrono::duration_cast<std::chrono::microseconds>(end - actualStart).count()
              << "\n";

    if (policy == Comparison::CORNERS) {
      const std::array<std::array<unsigned, 3>, 4> expected{{{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 255}}};

      for (std::size_t corner = 0; corner < expected.size(); ++corner) {
        const auto x = (corner % 2 == 0 ? left->size.width / 8 : left->size.width * 7 / 8);
        const auto y = (corner / 2 == 0 ? left->size.height / 8 : left->size.height * 7 / 8);
        const auto offset = (static_cast<std::size_t>(y) * left->size.width + x) * 3;

        for (std::size_t channel = 0; channel < 3; ++channel) {
          for (const auto *image : {left.get(), right.get()}) {
            require(std::abs(static_cast<int>(image->pixels[offset + channel]) -
                             static_cast<int>(expected[corner][channel])) <= 12,
                    "A scan corner changed color, position, or orientation");
          }
        }
      }

      require(diff.mean <= 12.0, "Patterned scan mean error exceeded its interpolation allowance");
    } else if (policy == Comparison::ROTATED) {
      require(diff.mean <= 8.0, "Rotated gray pattern exceeds the sampling tolerance");
    } else if (policy == Comparison::TEXT) {
      // Standard font outlines are deliberately independent. Check the full
      // page plus the title band to catch missing or misplaced text.
      require(diff.mean < 15, "Reference page differs beyond the text allowance");
      if (page == 0) {
        for (const auto *image : {left.get(), right.get()}) {
          unsigned ink{};
          for (int y = 160; y < 240; ++y) {
            for (int x = 80; x < 420; ++x) {
              const auto offset = (static_cast<std::size_t>(y) * image->size.width + x) * 3;
              if (image->pixels.at(offset) > 200)
                ++ink;
            }
          }
          require(ink > 300, "Missing white title on the first PDF page");
        }
      }
    } else if (policy == Comparison::EXACT) {
      require(diff.maximum == 0, "Raster differs from PDFium");
    } else if (policy == Comparison::UNIFORM) {
      // Independent interpolation can affect edge pixels. Both the worst error
      // and the whole-page mean are bounded, so missing content cannot pass.
      require(diff.maximum <= 12 && diff.mean <= 2.0, "Scan RGB differs beyond the documented tolerance");
    }
  }
}

void cancellationAndLimits(const fs::path &path) {
  PdfOptions options;
  options.engine = PdfEngine::NATIVE_ONLY;
  const auto source = openPdf(path, options);
  std::stop_source cancelled;
  cancelled.request_stop();
  unsigned calls{};
  rejects(
    [&] {
      source->renderPage(
        0, {},
        [&](std::size_t) {
          ++calls;
        },
        cancelled.get_token());
    },
    ErrorCode::IO_ERROR, "Pre-cancelled rendering must report IO_ERROR");
  require(calls == 0, "Pre-cancelled rendering admitted memory");
  Limits small;
  small.maxImagePixels = 1;
  rejects(
    [&] {
      source->renderPage(0, small, [&](std::size_t) {
        ++calls;
      });
    },
    ErrorCode::LIMIT_EXCEEDED, "Pixel limit was not enforced");
  require(calls == 0, "A rejected pixel limit reached admission");

  struct Rejected final : reader_pdf::Error {
    Rejected() : reader_pdf::Error(reader_pdf::ErrorCode::LIMIT, "Rejected by caller") {
    }
  };

  try {
    source->renderPage(0, {}, [&](std::size_t) {
      ++calls;
      throw Rejected();
    });
    require(false, "Admission exception was lost");
  } catch (const Rejected &) {
    require(calls == 1, "Rejected admission was retried");
  }

  options.maxFileBytes = 1;
  rejects(
    [&] {
      openPdf(path, options);
    },
    ErrorCode::LIMIT_EXCEEDED, "PDF source byte limit was not enforced");
}

std::string deflateStream(const std::string &text) {
  auto size = mz_compressBound(static_cast<mz_ulong>(text.size()));
  std::string result(size, '\0');
  require(mz_compress(reinterpret_cast<unsigned char *>(result.data()), &size,
                      reinterpret_cast<const unsigned char *>(text.data()),
                      static_cast<mz_ulong>(text.size())) == MZ_OK,
          "Cannot encode PDF test stream");
  result.resize(size);
  return result;
}

void jpeg2000(Fixtures &files) {
  using namespace reader::test_pdf;
  const auto jp2 = scanJpx();
  const std::span data(reinterpret_cast<const std::uint8_t *>(jp2.data()), jp2.size());
  const auto samples = decodeScanJpx(data, 4, 4, 3, {});
  require(samples.size() == 48, "Unexpected JPEG 2000 sample size");

  for (std::size_t i = 0; i < samples.size(); i += 3) {
    require(samples[i] == 50 && samples[i + 1] == 120 && samples[i + 2] == 190, "JPEG 2000 planes changed");
  }

  const auto start = jp2.find("jp2c");
  require(start != std::string::npos && decodeScanJpx(data.subspan(start + 4), 4, 4, 3, {}) == samples,
          "Raw JPEG 2000 differs from its container");

  rejects([&] { decodeScanJpx(data, 4, 5, 3, {}); }, ErrorCode::INVALID_IMAGE, "JPX dimensions not checked");
  rejects([&] { decodeScanJpx(data, 4, 4, 1, {}); }, ErrorCode::INVALID_IMAGE, "JPX components not checked");
  rejects([&] { decodeScanJpx(data.first(data.size() - 1), 4, 4, 3, {}); }, ErrorCode::INVALID_IMAGE,
          "Truncated JP2 box accepted");
  rejects([&] { decodeScanJpx(data, 32768, 32768, 4, {}); }, ErrorCode::LIMIT_EXCEEDED, "JPX limit not checked");

  std::stop_source stop;
  stop.request_stop();
  rejects([&] { decodeScanJpx(data, 4, 4, 3, stop.get_token()); }, ErrorCode::IO_ERROR, "JPX cancellation lost");

  ScanPage page{4, 4, false, false, jp2};
  page.jpx = true;
  page.decodeParameters = " /CVJPX true";
  const auto path = files.write("solid-jp2.pdf", scanPdf({page}));
  compare(path, PdfEngine::NATIVE_ONLY, 144, Comparison::UNIFORM);
  cancellationAndLimits(path);
}

void jpegColorTransforms(Fixtures &files) {
  using namespace reader::test_pdf;
  // One 1x1 baseline MCU with four constant blocks, unit quantizers and
  // one-bit zero-DC and end-of-block codes. APP14 selects YCCK or CMYK.
  ScanPage inks{1, 1, false, true, scanBytes(
      "ffd8ffee000e41646f626500640000000002ffdb00430001010101010101010101010101010101010101010101010101"
      "010101010101010101010101010101010101010101010101010101010101010101010101010101ffc400260001000000"
      "00000000000000000000000000100100000000000000000000000000000000ffc0001408000100010401110002110003"
      "1100041100ffda000e040100020003000400003f0000ffd9")};
  inks.cmyk = true;
  const std::span data(reinterpret_cast<const std::uint8_t *>(inks.samples.data()), inks.samples.size());
  require(decodeScanJpeg(data, 1, 1, 4, {}) == std::vector<std::uint8_t>{127, 127, 127, 128}, "YCCK planes");
  rejects([&] { decodeScanJpeg(data, 2, 1, 4, {}); }, ErrorCode::INVALID_IMAGE, "CMYK width not checked");
  compare(files.write("ycck.pdf", scanPdf({inks})), PdfEngine::NATIVE_ONLY, 144, Comparison::UNIFORM);
  inks.samples.at(17) = 0;
  require(decodeScanJpeg(data, 1, 1, 4, {}) == std::vector<std::uint8_t>{128, 128, 128, 128}, "CMYK planes");
  compare(files.write("cmyk.pdf", scanPdf({inks})), PdfEngine::NATIVE_ONLY, 144, Comparison::UNIFORM);

  ScanPage ycbcr{4, 4, false, true, scanJpeg()};
  ycbcr.decodeParameters = " /DecodeParms << /ColorTransform 1 >>";
  compare(files.write("ycbcr.pdf", scanPdf({ycbcr})), PdfEngine::NATIVE_ONLY, 144, Comparison::UNIFORM);

  // Reinterpret the three constant planes as red, green and blue by
  // changing their identifiers in both the frame and the scan header.
  auto rgb = ycbcr;
  const auto frame = rgb.samples.find("\xff\xc0"), scan = rgb.samples.find("\xff\xda");
  require(frame != std::string::npos && scan != std::string::npos, "Expected baseline JPEG headers");
  for (std::size_t channel = 0; channel < 3; ++channel) {
    rgb.samples.at(frame + 10 + 3 * channel) = "RGB"[channel];
    rgb.samples.at(scan + 5 + 2 * channel) = "RGB"[channel];
  }

  rgb.decodeParameters = " /DecodeParms << /ColorTransform 0 >>";
  compare(files.write("explicit-rgb.pdf", scanPdf({rgb})), PdfEngine::NATIVE_ONLY, 144, Comparison::UNIFORM);
}

void fixtures() {
  using namespace reader::test_pdf;
  Fixtures files;
  jpeg2000(files);
  jpegColorTransforms(files);
  const auto rgb = std::string("\x32\x78\xbe", 3);
  const auto gray = std::string("\x80", 1);
  const auto single = files.write("rgb.pdf", scanPdf({{1, 1, false, false, rgb}}));
  const auto multiple = files.write("multipage.pdf", scanPdf({{1, 1, false, false, rgb}, {1, 1, true, false, gray}}));
  const auto large = files.write("indexed.pdf", scanPdf({{1, 1, false, false, rgb}}, reader_pdf::Limits{}.maxFileBytes));
  compare(large, PdfEngine::NATIVE_ONLY, DEFAULT_PDF_DPI, Comparison::UNIFORM);
  compare(large, PdfEngine::PREFER_NATIVE, DEFAULT_PDF_DPI, Comparison::EXACT);
  PdfOptions limited;
  limited.engine = PdfEngine::NATIVE_ONLY;
  limited.maxIndexedBytes = fs::file_size(large) - 1;
  rejects([&] { openPdf(large, limited); }, ErrorCode::UNSUPPORTED_FORMAT, "Native index cap was ignored");

  const auto jpeg = files.write("jpeg.pdf", scanPdf({{4, 4, false, true, scanJpeg()}}));
  // zlib-compressed single RGB pixel, identical to rgb.pdf.
  const std::string compressed("\x78\x9c\x33\xaa\xd8\x07\x00\x02\x47\x01\x69", 11);
  const auto flate = files.write("flate.pdf", scanPdf({{1, 1, false, false, compressed, true}}));
  const auto colors = std::string("\xff\x00\x00\x00\xff\x00\x00\x00\xff\xff\xff\xff", 12);
  const auto pattern = files.write("corners.pdf", scanPdf({{2, 2, false, false, colors}}));
  const auto vector = files.write("vector.pdf", originalPdf());
  const auto unsupported = files.write("external-action.pdf", originalPdf(Variant::EXTERNAL_ACTION));

  for (const auto &path : {single, multiple, jpeg, flate}) {
    for (int dpi : {73, 144}) {
      compare(path, PdfEngine::NATIVE_ONLY, dpi, Comparison::UNIFORM);
    }
  }

  for (int dpi : {73, 144}) {
    compare(pattern, PdfEngine::NATIVE_ONLY, dpi, Comparison::CORNERS);
  }

  // Fractional geometry exercises resampling with different horizontal and
  // vertical ratios. Include all quarter turns on a non-square source.
  std::vector<ScanPage> rotated;
  for (const int rotation : {0, 90, 180, 270}) {
    std::string stripes;
    for (int y = 0; y < 24; ++y) {
      for (int x = 0; x < 32; ++x) {
        stripes += static_cast<char>(32 + 60 * ((x + y + 2 * (rotation / 90)) % 4));
      }
    }

    rotated.push_back({32, 24, true, false, stripes, false, rotation, "90.5", "125.25"});
  }

  compare(files.write("rotated.pdf", scanPdf(rotated)), PdfEngine::NATIVE_ONLY, 144, Comparison::ROTATED);
  cancellationAndLimits(multiple);
  compare(single, PdfEngine::PREFER_NATIVE, DEFAULT_PDF_DPI, Comparison::EXACT);
  const auto wrongSize = files.write("different-dimensions.pdf", scanPdf({{1, 1, false, true, scanJpeg()}}));
  const auto shortSamples = files.write("short.pdf", scanPdf({{2, 1, false, false, compressed, true}}));
  PdfOptions preferred;
  preferred.engine = PdfEngine::PREFER_NATIVE;

  for (const auto &path : {wrongSize, shortSamples}) {
    const auto source = openPdf(path, preferred);
    rejects(
      [&] {
        render(*source, 0);
      },
      ErrorCode::INVALID_IMAGE, "Mismatched scan dimensions must fail rendering");
  }

  const auto changed = files.write("changed.pdf", scanPdf({{1, 1, false, false, rgb}}));
  const auto source = openPdf(changed, preferred);
  std::ofstream(changed, std::ios::binary | std::ios::app) << " ";
  rejects(
    [&] {
      render(*source, 0);
    },
    ErrorCode::IO_ERROR, "Changed scan source was rendered");

  compare(vector, PdfEngine::NATIVE_ONLY, 144, Comparison::EXACT);
  compare(files.write("composite.pdf", reader_pdf::test::mixed()), PdfEngine::NATIVE_ONLY, 144, Comparison::EXACT);
  compare(files.write("packed.pdf", reader_pdf::test::packed(deflateStream, true)), PdfEngine::NATIVE_ONLY, 144,
          Comparison::EXACT);
  compare(fs::path(READER_PDF_SAMPLE), PdfEngine::NATIVE_ONLY, 144, Comparison::TEXT);
  PdfOptions native;
  native.engine = PdfEngine::NATIVE_ONLY;
  const auto padded = [&](std::string suffix) {
    return reader_pdf::test::packed(
      [&](const std::string &text) {
        return deflateStream(text) + suffix;
      },
      true);
  };
  compare(files.write("included-eol.pdf", padded("\n")), PdfEngine::NATIVE_ONLY, 144, Comparison::EXACT);
  compare(files.write("included-crlf.pdf", padded("\r\n")), PdfEngine::NATIVE_ONLY, 144, Comparison::EXACT);
  const auto trailing = files.write("flate-tail.pdf", padded("\nX"));
  rejects(
    [&] {
      openPdf(trailing, native);
    },
    ErrorCode::INVALID_DOCUMENT, "Non-EOL Flate suffix accepted");
  rejects(
    [&] {
      openPdf(unsupported, native);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Native-only mode must reject an external action instead of silently falling back");
  compare(unsupported, PdfEngine::PREFER_NATIVE, DEFAULT_PDF_DPI, Comparison::EXACT);
  const auto linearized = files.write("linearized.pdf", reader_pdf::test::linearizedPdf());
  compare(linearized, PdfEngine::NATIVE_ONLY, DEFAULT_PDF_DPI, Comparison::EXACT);
  compare(linearized, PdfEngine::PREFER_NATIVE, DEFAULT_PDF_DPI, Comparison::EXACT);
  std::cout << "PDF comparison corpus passed.\n";
}

void help() {
  std::cout << "Compare Reader PDF engines using owned scan fixtures and optional local PDF.\n"
               "Usage: reader_pdf_comparison_tests [--file FILE] [--help]\n"
               "Without arguments run the fixture corpus. --file compares one existing local PDF.\n"
               "Both engines execute in this process. No network or user files are modified.\n"
               "Print metadata, page sizes, per-channel differences and timings in microseconds.\n"
               "Exit 0 for pass/help, 1 for a mismatch, unsupported document or I/O error, 2 for usage.\n"
               "RU: сравнение PDF-движков на встроенных образцах или локальном файле --file.\n"
               "Выводятся размер страниц, различия цветов и время. Входной файл не меняется.\n"
               "Коды: 0 — успех/справка, 1 — несовпадение или ошибка, 2 — неверные аргументы.\n";
}
} // namespace

template <class Character> int run(int argc, Character **argv) {
  if (argc == 2 && fs::path(argv[1]) == fs::path("--help")) {
    help();

    return 0;
  }

  if (argc != 1 && !(argc == 3 && fs::path(argv[1]) == fs::path("--file"))) {
    help();

    return 2;
  }

  try {
    if (argc == 3) {
      compare(fs::path(argv[2]), PdfEngine::NATIVE_ONLY, DEFAULT_PDF_DPI, Comparison::REPORT);
    } else {
      fixtures();
    }

    return 0;
  } catch (const std::exception &error) {
    std::cerr << "PDF comparison failed: " << error.what() << '\n';

    return 1;
  }
}

#if defined(_WIN32) && defined(_MSC_VER)
int wmain(int argc, wchar_t **argv) {
  return run(argc, argv);
}
#else
int main(int argc, char **argv) {
  return run(argc, argv);
}
#endif
