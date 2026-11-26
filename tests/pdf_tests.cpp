// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "pdf_fixtures.hpp"
#include "reader/image.hpp"
#include "reader/pdf.hpp"

#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
namespace fs = std::filesystem;
using namespace reader;
using reader::test_pdf::originalPdf;
using reader::test_pdf::Variant;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

template <class F> void rejects(F operation, ErrorCode expected, const char *message) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == expected, message);

    return;
  }

  throw std::runtime_error(message);
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-pdf-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create private PDF fixtures");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root.parent_path() == fs::temp_directory_path() && root.filename().string().starts_with("reader-pdf-tests-")) {
      fs::remove_all(root, ignored);
    }
  }

  fs::path root;
};

void write(const fs::path &path, const std::string &bytes) {
  std::ofstream output(path, std::ios::binary);

  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  check(static_cast<bool>(output), "Cannot write original PDF fixture");
}

void pixel(const RgbImage &image, int x, int y, std::array<std::uint8_t, 3> expected, const char *message) {
  const auto index = (static_cast<std::size_t>(y) * image.size.width + x) * 3;

  check(image.pixels.size() == static_cast<std::size_t>(image.size.width) * image.size.height * 3 &&
          image.pixels[index] == expected[0] && image.pixels[index + 1] == expected[1] &&
          image.pixels[index + 2] == expected[2],
        message);
}

std::shared_ptr<const RgbImage> render(const PageSource &source, std::size_t index) {
  std::size_t admitted{};
  auto image = source.renderPage(index, {}, [&](std::size_t bytes) {
    check(admitted == 0 && bytes > 0, "PDF did not invoke one positive pre-allocation admission");
    admitted = bytes;
  });

  check(image && admitted == image->pixels.size(), "PDF RGB bytes differ from pre-allocation admission");

  return image;
}

void basic(const fs::path &root) {
  const auto path = root / "opaque-name.data";

  write(path, originalPdf());

  const auto source = openPdf(path);

  check(source->format() == BookFormat::PDF && source->sourcePath() == fs::canonical(path) &&
          source->title() == "PDF Ω 🙂" && source->pages().size() == 3 && source->fingerprint() != 0,
        "PDF metadata/title/page count did not survive native loading");
  check(source->pages()[0].id != source->pages()[1].id && source->pages()[0].encodedBytes == 0,
        "PDF logical page identities/pixel-source metadata are invalid");

  const auto outline = source->outline();

  check(outline.size() == 3 && outline[0].title == "Red portrait" && outline[0].page == 0 && outline[0].depth == 0 &&
          outline[1].title == "Green Ω" && outline[1].page == 1 && outline[1].depth == 1 && outline[2].page == 2 &&
          outline[2].depth == 0,
        "PDF outline order, nested Unicode title or local action destination changed");

  auto first = render(*source, 0);

  check(first->size == PixelSize{144, 288}, "PDF portrait geometry did not use 144 DPI");
  pixel(*first, 72, 216, {255, 0, 0}, "PDF red pixels have incorrect channels or orientation");
  pixel(*first, 72, 32, {255, 255, 255}, "PDF transparent page area did not receive a white background");

  const auto second = render(*source, 1);
  const auto third = render(*source, 2);

  check(second->size == PixelSize{288, 144} && third->size == PixelSize{288, 144},
        "PDF landscape or rotated crop geometry changed");
  pixel(*second, 144, 72, {0, 255, 0}, "PDF landscape page did not render green");
  pixel(*third, 144, 72, {0, 0, 255}, "PDF crop/rotation did not retain blue RGB pixels");

  std::weak_ptr<const RgbImage> weak = first;

  first.reset();
  check(weak.expired(), "PDF provider retained an unaccounted owning pixel alias");

  PdfOptions lower;

  lower.dpi = 73;

  const auto smaller = openPdf(path, lower);
  const auto image = render(*smaller, 0);

  check(smaller->fingerprint() == source->fingerprint() && smaller->pages()[0].id == source->pages()[0].id &&
          image->size == PixelSize{73, 146},
        "PDF DPI changed logical source identity or odd RGB stride changed raster dimensions");
  pixel(*image, 36, 109, {255, 0, 0}, "PDF odd-stride raster corrupted RGB channels or rows");
}

void boundsAndCancellation(const fs::path &root) {
  const auto path = root / "bounds.pdf";

  write(path, originalPdf());

  const auto source = openPdf(path);
  auto options = PdfOptions{};

  options.maxFileBytes = 1;
  rejects(
    [&] {
      openPdf(path, options);
    },
    ErrorCode::LIMIT_EXCEEDED, "PDF input limit was ignored");
  options = {};
  options.maxPages = 2;
  rejects(
    [&] {
      openPdf(path, options);
    },
    ErrorCode::LIMIT_EXCEEDED, "PDF page count limit was ignored");
  options = {};
  options.maxMetadataBytes = 1;
  rejects(
    [&] {
      openPdf(path, options);
    },
    ErrorCode::LIMIT_EXCEEDED, "PDF metadata limit was ignored");
  options = {};
  options.maxOutlineEntries = 2;
  rejects(
    [&] {
      openPdf(path, options);
    },
    ErrorCode::LIMIT_EXCEEDED, "PDF outline work limit was ignored");
  options = {};
  options.dpi = 301;
  rejects(
    [&] {
      openPdf(path, options);
    },
    ErrorCode::LIMIT_EXCEEDED, "PDF maximum DPI was ignored");
  options.dpi = 35;
  rejects(
    [&] {
      openPdf(path, options);
    },
    ErrorCode::LIMIT_EXCEEDED, "PDF minimum DPI was ignored");

  Limits limits;
  unsigned calls{};

  limits.maxImagePixels = 1;
  rejects(
    [&] {
      source->renderPage(0, limits, [&](std::size_t) {
        ++calls;
      });
    },
    ErrorCode::LIMIT_EXCEEDED, "PDF pixel limit was ignored");
  check(calls == 0, "PDF called allocation admission after an already failed geometry limit");
  rejects(
    [&] {
      source->renderPage(3, {}, [&](std::size_t) {
        ++calls;
      });
    },
    ErrorCode::INVALID_DOCUMENT, "PDF out-of-range index was accepted");
  check(calls == 0, "PDF invalid index called allocation admission");
  rejects(
    [&] {
      source->renderPage(0, {}, [&](std::size_t) {
        ++calls;
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Original rejected reservation");
      });
    },
    ErrorCode::LIMIT_EXCEEDED, "PDF swallowed rejected pixel admission");
  check(calls == 1, "PDF reservation was not attempted exactly once");

  std::stop_source stopped;

  stopped.request_stop();
  rejects(
    [&] {
      source->renderPage(
        0, {},
        [&](std::size_t) {
          ++calls;
        },
        stopped.get_token());
    },
    ErrorCode::IO_ERROR, "PDF did not honor already cancelled work");
  check(calls == 1, "PDF allocated a page after observing cancellation");

  std::stop_source duringAdmission;

  rejects(
    [&] {
      source->renderPage(
        0, {},
        [&](std::size_t) {
          duringAdmission.request_stop();
        },
        duringAdmission.get_token());
    },
    ErrorCode::IO_ERROR, "PDF ignored cancellation after reservation");

  // Client admission may enter the PDF API; it must run outside the native mutex.
  auto reentrant = source->renderPage(0, {}, [&](std::size_t) {
    const auto other = openPdf(path);

    check(other->pages().size() == 3, "PDF admission could not open an independent source");
  });

  check(reentrant->size.width == 144, "PDF admission reentrancy damaged rendering");
}

void malformedAndOptionalMetadata(const fs::path &root) {
  const auto bad = root / "bad.pdf";

  write(bad, "This is original non-PDF text.\n");
  rejects(
    [&] {
      openPdf(bad);
    },
    ErrorCode::INVALID_DOCUMENT, "Non-PDF bytes were accepted");
  write(bad, originalPdf(Variant::EMPTY));
  rejects(
    [&] {
      openPdf(bad);
    },
    ErrorCode::INVALID_DOCUMENT, "Empty PDF page tree was accepted");
  write(bad, originalPdf(Variant::PROTECTED));
  rejects(
    [&] {
      openPdf(bad);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Protected PDF lacked unsupported-format diagnostic");

  for (const auto variant : {Variant::NO_TITLE, Variant::NO_OUTLINE, Variant::CYCLIC_OUTLINE,
                             Variant::INVALID_DESTINATION, Variant::EXTERNAL_ACTION}) {
    const auto path = root / (std::to_string(static_cast<int>(variant)) + ".pdf");

    write(path, originalPdf(variant));

    const auto source = openPdf(path);

    if (variant == Variant::NO_TITLE) {
      const auto bytes = path.stem().u8string();

      check(source->title() == std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size()),
            "PDF empty title did not fall back to the filename");
    } else if (variant == Variant::NO_OUTLINE) {
      check(source->outline().empty(), "PDF without an outline invented authored bookmarks");
    } else if (variant == Variant::CYCLIC_OUTLINE) {
      check(source->outline().size() <= 3, "Cyclic PDF bookmarks did not terminate");
    } else {
      check(source->outline().size() == 2, "Unsupported PDF destination was exposed as a local page");
    }
  }

  rejects(
    [&] {
      openPdf(root / "missing.pdf");
    },
    ErrorCode::IO_ERROR, "Missing PDF source was accepted");
}

void concurrencyAndChanges(const fs::path &root) {
  const auto path = root / fs::path(std::u8string(u8"книга.pdf"));

  write(path, originalPdf());

  auto source = openPdf(path);
  auto other = openPdf(path);
  auto left = std::async(std::launch::async, [&] {
    return render(*source, 0);
  });
  auto right = std::async(std::launch::async, [&] {
    return render(*source, 2);
  });
  auto independent = std::async(std::launch::async, [&] {
    return render(*other, 1);
  });
  auto samePage = std::async(std::launch::async, [&] {
    return render(*source, 0);
  });

  pixel(*left.get(), 72, 216, {255, 0, 0}, "Concurrent PDF portrait rendering shared mutable pixels");
  pixel(*right.get(), 144, 72, {0, 0, 255}, "Concurrent PDF crop rendering shared mutable state");
  pixel(*independent.get(), 144, 72, {0, 255, 0}, "Independent PDF documents corrupted process-wide native state");
  pixel(*samePage.get(), 72, 216, {255, 0, 0}, "Concurrent same-page calls corrupted native render state");

  std::barrier admitted(2);
  std::stop_source cancelled;
  std::atomic<unsigned> admissionCalls{};

  // Both calls own separate admissions for the same page. Cancellation at this
  // boundary must not poison the surviving job or its document input state.
  // This is deterministic; it does not claim every progressive interleaving.
  auto cancelledJob = std::async(std::launch::async, [&] {
    rejects(
      [&] {
        source->renderPage(
          0, {},
          [&](std::size_t) {
            ++admissionCalls;
            admitted.arrive_and_wait();
            cancelled.request_stop();
          },
          cancelled.get_token());
      },
      ErrorCode::IO_ERROR, "Concurrent PDF cancellation did not retain its typed failure");
  });
  auto survivingJob = std::async(std::launch::async, [&] {
    return source->renderPage(0, {}, [&](std::size_t) {
      ++admissionCalls;
      admitted.arrive_and_wait();
    });
  });

  cancelledJob.get();
  pixel(*survivingJob.get(), 72, 216, {255, 0, 0}, "Cancelled PDF job corrupted its same-page survivor");
  check(admissionCalls == 2, "Concurrent PDF jobs did not each admit their pixels exactly once");

  auto pixels = render(*source, 1);

  source.reset();
  other.reset();
  pixel(*pixels, 144, 72, {0, 255, 0}, "PDF pixel ownership did not survive source destruction");

  const auto changedPath = root / "changed.pdf";

  write(changedPath, originalPdf());

  const auto changed = openPdf(changedPath);

  write(changedPath, originalPdf() + "\n% Original changed source bytes\n");

  unsigned calls{};

  rejects(
    [&] {
      changed->renderPage(0, {}, [&](std::size_t) {
        ++calls;
      });
    },
    ErrorCode::IO_ERROR, "PDF source change was not detected before rendering");
  check(calls == 0, "Changed PDF source reached pixel allocation");
  check(changed->pages().size() == 3 && !changed->title().empty(), "PDF metadata getters performed source I/O");
}
} // namespace

int main() {
  try {
    Fixtures fixtures;

    basic(fixtures.root);
    boundsAndCancellation(fixtures.root);
    malformedAndOptionalMetadata(fixtures.root);
    concurrencyAndChanges(fixtures.root);

    std::cout << "PDF metadata, outline, RGB rendering, geometry, admission, cancellation and independent native calls "
                 "passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
