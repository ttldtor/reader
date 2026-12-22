// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/position.hpp"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <pugixml.hpp>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using namespace reader;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

void write(const fs::path &path, const std::string &data) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << data;
  check(static_cast<bool>(output), "fixture write failed");
}

std::string read(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);

  return {std::istreambuf_iterator<char>(input), {}};
}

void replace(std::string &text, const std::string &oldValue, const std::string &newValue) {
  auto at = text.find(oldValue);

  check(at != std::string::npos, "fixture attribute missing");
  text.replace(at, oldValue.size(), newValue);
}

void *denyAllocation(std::size_t) {
  return nullptr;
}

class DenyPugiAllocations {
public:
  DenyPugiAllocations()
      : allocate_(pugi::get_memory_allocation_function()), deallocate_(pugi::get_memory_deallocation_function()) {
    pugi::set_memory_management_functions(denyAllocation, deallocate_);
  }

  ~DenyPugiAllocations() {
    pugi::set_memory_management_functions(allocate_, deallocate_);
  }

  DenyPugiAllocations(const DenyPugiAllocations &) = delete;
  DenyPugiAllocations &operator=(const DenyPugiAllocations &) = delete;

private:
  pugi::allocation_function allocate_;
  pugi::deallocation_function deallocate_;
};

int main() {
  auto root = fs::temp_directory_path() /
              ("reader-position-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

  try {
    fs::create_directories(root);

    auto book = root / fs::path(u8"книга.fb2");
    auto other = root / "other.fb2";
    auto directory = root / "positions";

    write(book, "first book");
    write(other, "second book");
    PositionStore store(directory);
    check(!store.load(book), "missing state");
    check(!fs::exists(directory), "load created directory");
    PositionStore defaults;
    check(!defaults.directory().empty(), "default directory empty");
    ReadingPosition original{{42, 0.625}, Alignment::JUSTIFY, 72, false};
    store.save(book, original);
    store.save(other, ReadingPosition{{8, 0.25}, Alignment::CENTER, 100, true});

    auto loaded = PositionStore(directory).load(book);

    check(loaded && loaded->anchor.block == 42 && loaded->anchor.fraction == 0.625 &&
            loaded->alignment == Alignment::JUSTIFY && loaded->columns == 72 && !loaded->images,
          "roundtrip failed");

    auto otherLoaded = store.load(other);

    check(otherLoaded && otherLoaded->anchor.block == 8, "independent books failed");
    fs::path state;
    for (const auto &entry : fs::directory_iterator(directory)) {
      if (read(entry.path()).find("block=\"42\"") != std::string::npos)
        state = entry.path();
    }
    check(!state.empty(), "state file missing");

    auto good = read(state);
    auto folder = root / "comic-folder";

    fs::create_directories(folder);
    ReadingPosition comicPosition{{2, 0.25}, Alignment::LEFT, 90, true};
    comicPosition.pageId = "chapter/003.png";
    comicPosition.pageView = {PageFit::WIDTH, 150, 11, 88};
    comicPosition.comicFingerprint = 123456;
    store.save(folder, comicPosition);

    auto comicLoaded = store.load(folder);

    check(comicLoaded && comicLoaded->pageId == comicPosition.pageId && comicLoaded->pageView.fit == PageFit::WIDTH &&
            comicLoaded->pageView.zoomPercent == 150 && comicLoaded->pageView.offsetX == 11 &&
            comicLoaded->pageView.offsetY == 88 && comicLoaded->comicFingerprint == 123456,
          "Comic folder page/zoom state must roundtrip");

    auto exact = original;

    exact.textByteOffset = 123456789012345ULL;
    store.save(book, exact);

    auto exactLoaded = store.load(book);

    check(exactLoaded && exactLoaded->textByteOffset == exact.textByteOffset,
          "Exact canonical byte bookmark must survive without narrowing");
    auto exactXml = read(state);

    for (const auto invalidOffset : {"-1", "18446744073709551616", "4junk", ""}) {
      auto malformed = exactXml;

      replace(malformed, "text_byte=\"123456789012345\"", std::string("text_byte=\"") + invalidOffset + "\"");
      write(state, malformed);
      check(!store.load(book), "Invalid exact bookmark accepted");
    }
    auto raw = original;

    raw.sourceByteOffset = 4294967313ULL;
    store.save(book, raw);

    auto rawLoaded = store.load(book);

    check(rawLoaded && rawLoaded->sourceByteOffset == raw.sourceByteOffset && !rawLoaded->textByteOffset,
          "Original-file bookmark above 4 GiB must remain distinct and lossless");

    const auto rawXml = read(state);

    check(rawXml.find("version=\"4\"") != std::string::npos, "Original bytes need their own schema version");

    for (const auto invalidOffset : {"-1", "18446744073709551616", "4junk", ""}) {
      auto malformed = rawXml;

      replace(malformed, "source_byte=\"4294967313\"", std::string("source_byte=\"") + invalidOffset + "\"");
      write(state, malformed);
      check(!store.load(book), "Invalid original-byte bookmark accepted");
    }

    auto ambiguousXml = rawXml;

    replace(ambiguousXml, "source_byte=\"4294967313\"", "source_byte=\"4294967313\" text_byte=\"17\"");
    write(state, ambiguousXml);
    check(!store.load(book), "Ambiguous byte coordinate systems must not be loaded");

    for (const bool page : {false, true}) {
      auto ambiguous = raw;

      if (page) {
        ambiguous.pageId = "page.png";
      } else {
        ambiguous.textByteOffset = 17;
      }

      bool rejected = false;

      try {
        store.save(book, ambiguous);
      } catch (const ReaderError &) {
        rejected = true;
      }

      check(rejected, "Original bytes must not coexist with paragraph or fixed-page coordinates");
      check(read(state) == ambiguousXml, "Invalid save must not overwrite previous state");
    }

    for (std::uint32_t fraction : {0u, 65536u}) {
      auto generated = original;
      generated.generatedImageFraction = fraction;
      store.save(book, generated);

      auto restored = store.load(book);
      check(restored && restored->generatedImageFraction == fraction && !restored->textByteOffset &&
              !restored->sourceByteOffset && restored->pageId.empty(),
            "Generated graphic position must roundtrip including both endpoints");
      const auto xml = read(state);
      check(xml.find("version=\"5\"") != std::string::npos, "Generated graphic needs schema five");
      check(xml.find("generated_image_fraction=\"" + std::to_string(fraction) + "\"") != std::string::npos,
            "Generated graphic fraction must be serialized");
    }

    auto generated = original;
    generated.generatedImageFraction = 65536;
    store.save(book, generated);
    const auto generatedXml = read(state);
    for (const auto invalidFraction : {"-1", "65537", "4294967296", "3junk", ""}) {
      auto malformed = generatedXml;
      replace(malformed, "generated_image_fraction=\"65536\"",
              std::string("generated_image_fraction=\"") + invalidFraction + "\"");
      write(state, malformed);
      check(!store.load(book), "Invalid generated graphic fraction accepted");
    }
    for (const auto extra : {" text_byte=\"17\"", " source_byte=\"17\""}) {
      auto ambiguousGenerated = generatedXml;
      replace(ambiguousGenerated, "generated_image_fraction=\"65536\"",
              std::string("generated_image_fraction=\"65536\"") + extra);
      write(state, ambiguousGenerated);
      check(!store.load(book), "Ambiguous generated and text coordinates accepted");
    }
    for (const auto &[before, after] : {std::pair{"page=\"\"", "page=\"page.png\""},
                                        {"manifest=\"0\"", "manifest=\"42\""},
                                        {"generated_image_fraction=\"65536\"", ""}}) {
      auto malformed = generatedXml;
      replace(malformed, before, after);
      write(state, malformed);
      check(!store.load(book), "Generated graphic with missing marker or comic position accepted");
    }
    auto wrongVersion = generatedXml;
    replace(wrongVersion, "version=\"5\"", "version=\"2\"");
    write(state, wrongVersion);
    check(!store.load(book), "Generated marker accepted in legacy schema");
    for (int coordinate = 0; coordinate < 5; ++coordinate) {
      auto ambiguousGenerated = generated;
      if (coordinate == 0)
        ambiguousGenerated.textByteOffset = 0;
      if (coordinate == 1)
        ambiguousGenerated.sourceByteOffset = 0;
      if (coordinate == 2)
        ambiguousGenerated.pageId = "page.png";
      if (coordinate == 3)
        ambiguousGenerated.comicFingerprint = 42;
      if (coordinate == 4)
        ambiguousGenerated.generatedImageFraction = 65537;
      bool rejectedGenerated = false;
      try {
        store.save(book, ambiguousGenerated);
      } catch (const ReaderError &) {
        rejectedGenerated = true;
      }
      check(rejectedGenerated && read(state) == wrongVersion,
            "Invalid generated position must not overwrite previous state");
    }

    write(state, good);
    check(!store.load(book)->textByteOffset && !store.load(book)->sourceByteOffset,
          "Version-two bookmark must retain legacy fallback");

    auto legacy = good;

    replace(legacy, "version=\"2\"", "version=\"1\"");
    write(state, legacy);
    check(store.load(book).has_value(), "Version-one text positions remain readable");
    write(state, good);

    bool allocationRejected = false;
    {
      DenyPugiAllocations denied;
      try {
        store.save(book, ReadingPosition{{99, 0.5}, Alignment::LEFT, 80, true});
      } catch (const std::exception &) {
        allocationRejected = true;
      }
    }
    check(allocationRejected, "XML allocation failure accepted");

    auto preserved = store.load(book);

    check(read(state) == good && preserved && preserved->anchor.block == 42,
          "XML allocation failure changed previous state");
    for (const auto &[before, after] : {std::pair{"fraction=\"0.625\"", "fraction=\"nan\""},
                                        {"fraction=\"0.625\"", "fraction=\"1.1\""},
                                        {"block=\"42\"", "block=\"1000001\""},
                                        {"columns=\"72\"", "columns=\"9\""},
                                        {"alignment=\"3\"", "alignment=\"9\""},
                                        {"version=\"2\"", "version=\"99\""},
                                        {"images=\"0\"", "images=\"2\""},
                                        {"fit=\"0\"", "fit=\"3\""},
                                        {"zoom=\"100\"", "zoom=\"24\""},
                                        {"zoom=\"100\"", "zoom=\"801\""},
                                        {"pan_x=\"0\"", "pan_x=\"-1\""},
                                        {"pan_y=\"0\"", "pan_y=\"131073\""},
                                        {"manifest=\"0\"", "manifest=\"invalid\""}}) {
      auto bad = good;

      replace(bad, before, after);
      write(state, bad);
      check(!store.load(book), "invalid state accepted");
    }
    auto mismatch = good;

    replace(mismatch, "source=\"", "source=\"different");
    write(state, mismatch);
    check(!store.load(book), "wrong identity accepted");
    write(state, "<broken");
    check(!store.load(book), "malformed state accepted");
    write(state, std::string(65537, 'x'));
    check(!store.load(book), "oversized state accepted");
    write(state, good);

    auto invalid = original;

    invalid.anchor.fraction = std::numeric_limits<double>::infinity();
    bool rejected = false;
    try {
      store.save(book, invalid);
    } catch (const ReaderError &) {
      rejected = true;
    }
    check(rejected && store.load(book).has_value(), "invalid save changed previous state");
    write(book, "changed size");
    check(!store.load(book), "stale state accepted");
    check(store.load(other).has_value(), "other state lost");
    fs::remove(book);
    check(!store.load(book), "missing book accepted");
    fs::remove_all(root);
    std::cout << "position tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    std::error_code ignored;
    fs::remove_all(root, ignored);

    return 1;
  }
}
