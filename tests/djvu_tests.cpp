// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/djvu.hpp"
#include "reader/image.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
using namespace reader;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

template <class Action> void rejects(Action action, ErrorCode code) {
  try {
    action();
  } catch (const ReaderError &error) {
    check(error.code == code, "DjVu failed with the wrong typed error");
    return;
  }

  throw std::runtime_error("DjVu unexpectedly accepted rejected input/action");
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-djvu-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create private DjVu fixtures");
  }

  ~Fixtures() {
    std::error_code error;

    if (root.parent_path() == fs::temp_directory_path() && root.filename().string().starts_with("reader-djvu-")) {
      fs::remove_all(root, error);
    }
  }

  fs::path root;
};

void appendInteger(std::string &out, unsigned value, unsigned bytes) {
  for (unsigned i = bytes; i > 0; --i) {
    out += static_cast<char>((value >> ((i - 1) * 8)) & 255);
  }
}

std::string chunk(std::string_view tag, const std::string &bytes, bool padding = true) {
  std::string result(tag);
  appendInteger(result, static_cast<unsigned>(bytes.size()), 4);
  result += bytes;

  if (padding && bytes.size() % 2) {
    result += '\0';
  }

  return result;
}

std::string original(unsigned width = 7, unsigned height = 3, unsigned rotation = 0, std::string tail = {}) {
  std::string info;
  appendInteger(info, width, 2);
  appendInteger(info, height, 2);
  info.append({26, 0, 44, 1, 22, static_cast<char>(rotation)});

  return "AT&T" + chunk("FORM", "DJVU" + chunk("INFO", info) + tail);
}

void write(const fs::path &path, const std::string &bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  check(static_cast<bool>(out), "Cannot write original DjVu fixture");
}

std::shared_ptr<const RgbImage> render(const PageSource &source, std::size_t page = 0) {
  std::size_t calls{}, admitted{};
  auto image = source.renderPage(page, {}, [&](std::size_t bytes) {
    ++calls;
    admitted = bytes;
  });
  check(calls == 1 && image && admitted == image->pixels.size(), "DjVu output admission/ownership mismatch");

  return image;
}

std::uint64_t fingerprint(const RgbImage &image) {
  std::uint64_t value = 14695981039346656037ULL;

  for (auto byte : image.pixels) {
    value ^= byte;
    value *= 1099511628211ULL;
  }

  return value;
}

void originalSource(const fs::path &root) {
  const auto path = root / fs::path(u8"Своя книга.djvu");
  write(path, original());
  auto source = openDjvu(path);
  check(source->format() == BookFormat::DJVU && source->pages().size() == 1 && source->outline().empty(),
        "Single DjVu metadata");
  check(source->title() == "Своя книга" && source->pages()[0].id == "page-1", "Owning UTF-8 metadata");
  auto image = render(*source);
  check(image->size == PixelSize{7, 3} && std::ranges::all_of(image->pixels,
                                                              [](auto byte) {
                                                                return byte == 255;
                                                              }),
        "Blank DjVu RGB");
  auto reduced = openDjvu(path, {.subsample = 2});
  check(render(*reduced)->size == PixelSize{4, 2}, "DjVu source reduction uses ceil dimensions");
  check(source->fingerprint() == reduced->fingerprint(), "Subsampling changed logical position identity");
  write(root / "rotation.djvu", original(7, 3, 5));
  check(render(*openDjvu(root / "rotation.djvu"))->size == PixelSize{3, 7}, "DjVu INFO rotation");
  write(root / "terminal-pad.djvu", original(7, 3, 0, chunk("ODDX", "x", false)));
  check(render(*openDjvu(root / "terminal-pad.djvu"))->size == PixelSize{7, 3},
        "Terminal odd IFF chunk must not require parent padding");
  source.reset();
  check(image->pixels.front() == 255 && image->pixels.back() == 255, "RGB did not outlive DjVu source");
}

void admissionAndLimits(const fs::path &root) {
  const auto path = root / "limits.djvu";
  const auto bytes = original();
  write(path, bytes);
  auto source = openDjvu(path, {.subsample = 1});
  rejects(
    [&] {
      openDjvu(path, {.maxFileBytes = bytes.size() - 1});
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [&] {
      openDjvu(path, {.maxMetadataBytes = 1});
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [&] {
      openDjvu(path, {.maxDecodeWork = 0});
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [&] {
      openDjvu(path, {.subsample = 17});
    },
    ErrorCode::LIMIT_EXCEEDED);
  bool admitted{};
  Limits limits;
  limits.maxImagePixels = 1;
  rejects(
    [&] {
      source->renderPage(0, limits, [&](std::size_t) {
        admitted = true;
      });
    },
    ErrorCode::LIMIT_EXCEEDED);
  check(!admitted, "DjVu called admission before rejecting output geometry");
  auto automatic = openDjvu(path);
  Limits automaticLimits;
  automaticLimits.maxImagePixels = 8;
  auto fitted = automatic->renderPage(0, automaticLimits, [](std::size_t) {
  });
  check(fitted->size == PixelSize{4, 2}, "Auto source reduction did not fit the pixel admission bound");
  auto nativeLimit = openDjvu(path, {.maxSourcePixels = 1});
  rejects(
    [&] {
      nativeLimit->renderPage(0, {}, [&](std::size_t) {
        admitted = true;
      });
    },
    ErrorCode::LIMIT_EXCEEDED);
  check(!admitted, "DjVu called admission before rejecting source geometry");
  rejects(
    [&] {
      source->renderPage(1, {}, [&](std::size_t) {
        admitted = true;
      });
    },
    ErrorCode::INVALID_DOCUMENT);
  rejects(
    [&] {
      source->renderPage(0, {}, [](std::size_t) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Original admission rejection");
      });
    },
    ErrorCode::LIMIT_EXCEEDED);
  auto tiny = openDjvu(path, {.maxDecoderBytes = 1});
  rejects(
    [&] {
      render(*tiny);
    },
    ErrorCode::LIMIT_EXCEEDED);
  auto reentrant = source->renderPage(0, {}, [&](std::size_t) {
    check(render(*source)->pixels.size() == 63, "Reentrant DjVu render");
  });
  check(reentrant->pixels.size() == 63, "Reentrant DjVu admission failed");
  std::stop_source stopped;
  stopped.request_stop();
  rejects(
    [&] {
      source->renderPage(
        0, {},
        [&](std::size_t) {
          admitted = true;
        },
        stopped.get_token());
    },
    ErrorCode::IO_ERROR);
  check(!admitted, "Cancelled render called admission");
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
    ErrorCode::IO_ERROR);
  std::barrier gate(2);
  auto task = [&] {
    return source->renderPage(0, {}, [&](std::size_t) {
      gate.arrive_and_wait();
    });
  };
  auto one = std::async(std::launch::async, task);
  auto two = std::async(std::launch::async, task);
  check(one.get()->pixels == two.get()->pixels, "Concurrent DjVu render states interfere");
  write(path, bytes + "modified");
  rejects(
    [&] {
      render(*source);
    },
    ErrorCode::IO_ERROR);
}

void malformed(const fs::path &root) {
  write(root / "truncated.djvu", "AT&TFORM");
  rejects(
    [&] {
      openDjvu(root / "truncated.djvu");
    },
    ErrorCode::INVALID_DOCUMENT);
  auto overflow = original();
  overflow[8] = static_cast<char>(0xff);
  write(root / "length.djvu", overflow);
  rejects(
    [&] {
      openDjvu(root / "length.djvu");
    },
    ErrorCode::INVALID_DOCUMENT);
  write(root / "unknown.djvu", "AT&T" + chunk("FORM", "WHAT"));
  rejects(
    [&] {
      openDjvu(root / "unknown.djvu");
    },
    ErrorCode::UNSUPPORTED_FORMAT);
  write(root / "include.djvu", original(7, 3, 0, chunk("INCL", "missing.djvu")));
  rejects(
    [&] {
      render(*openDjvu(root / "include.djvu"));
    },
    ErrorCode::UNSUPPORTED_FORMAT);
  write(root / "cycle.djvu", original(7, 3, 0, chunk("INCL", "page-1")));
  rejects(
    [&] {
      render(*openDjvu(root / "cycle.djvu"));
    },
    ErrorCode::INVALID_DOCUMENT);
  write(root / "codec.djvu", original(7, 3, 0, chunk("Smmr", "original unsupported fax")));
  rejects(
    [&] {
      render(*openDjvu(root / "codec.djvu"));
    },
    ErrorCode::UNSUPPORTED_FORMAT);
}

void oddSamplingGrid(const fs::path &root) {
  // Original 7x5 artwork, independently decoded with an offline reference tool.
  // The ordinary test uses only these authored bytes and expected gray pixels.
  constexpr std::array<unsigned char, 14> ENCODED{0x8f, 0x58, 0x9b, 0x94, 0xa7, 0x15, 0x4e,
                                                  0x39, 0xd0, 0x6c, 0x62, 0x83, 0x17, 0x03};
  const auto payload = chunk("Sjbz", {reinterpret_cast<const char *>(ENCODED.data()), ENCODED.size()});

  struct Case {
    unsigned rotation;
    PixelSize size;
    std::array<std::uint8_t, 12> gray;
  };

  const std::array<Case, 4> cases{{{0, {4, 3}, {191, 255, 255, 191, 127, 64, 191, 255, 127, 191, 64, 191}},
                                   {5, {3, 4}, {127, 127, 191, 191, 64, 255, 64, 191, 255, 191, 255, 191}},
                                   {2, {4, 3}, {191, 64, 191, 127, 255, 191, 64, 127, 191, 255, 255, 191}},
                                   {6, {3, 4}, {191, 255, 191, 255, 191, 64, 255, 64, 191, 191, 127, 127}}}};

  for (const auto &test : cases) {
    const auto path = root / ("odd-grid-" + std::to_string(test.rotation) + ".djvu");
    write(path, original(7, 5, test.rotation, payload));
    const auto image = render(*openDjvu(path, {.subsample = 2}));
    check(image->size == test.size && image->pixels.size() == test.gray.size() * 3,
          "Odd rotated DjVu sampling geometry");

    for (std::size_t pixel = 0; pixel < test.gray.size(); ++pixel) {
      for (std::size_t channel = 0; channel < 3; ++channel) {
        check(image->pixels[pixel * 3 + channel] == test.gray[pixel],
              "Odd rotated DjVu sampling lattice or gray coverage mismatch");
      }
    }
  }
}

void encodedSample(const fs::path &samples) {
  auto source = openDjvu(samples / "format-original.djvu");
  check(source->pages().size() == 3 && source->outline().size() == 3, "Original bundled DjVu index");
  check(source->outline()[0].page == 1 && source->outline()[1].page == 2 && source->outline()[2].page == 0,
        "Authored DjVu destinations");
  // Golden RGB fingerprints were independently compared with a test-only reference
  // decoder. The sample contains original artwork and requires no producer at build time.
  const std::array<std::uint64_t, 3> golden{2367259638860448233ULL, 10782336292988993073ULL, 15462213434604797040ULL};

  for (std::size_t page = 0; page < source->pages().size(); ++page) {
    auto image = render(*source, page);
    check(image->size == PixelSize{400, 1000}, "Original DjVu raster geometry");

    if (page < golden.size()) {
      check(fingerprint(*image) == golden[page], "Original DjVu entropy/raster golden mismatch");
    }
  }
}
} // namespace

int main(int argc, char **argv) {
  try {
    check(argc == 2, "Expected original samples directory");
    Fixtures fixtures;
    originalSource(fixtures.root);
    admissionAndLimits(fixtures.root);
    malformed(fixtures.root);
    oddSamplingGrid(fixtures.root);
    encodedSample(argv[1]);
    std::cout << "DjVu source contracts and original production rasters passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
