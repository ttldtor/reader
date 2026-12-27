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
#include <vector>
#ifdef _WIN32
#  define NOMINMAX
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/file.h>
#  include <unistd.h>
#endif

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

class ExternalPositionLease {
public:
  explicit ExternalPositionLease(const fs::path &path) {
#ifdef _WIN32
    handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                          nullptr);
    check(handle_ != INVALID_HANDLE_VALUE, "cannot acquire fixture position lease");
#else
    descriptor_ = ::open(path.c_str(), O_RDWR);
    check(descriptor_ >= 0, "cannot open fixture position lease");
    if (::flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
      ::close(descriptor_);
      descriptor_ = -1;
      throw std::runtime_error("cannot acquire fixture position lease");
    }
#endif
  }

  ~ExternalPositionLease() {
#ifdef _WIN32
    CloseHandle(handle_);
#else
    ::close(descriptor_);
#endif
  }

  ExternalPositionLease(const ExternalPositionLease &) = delete;
  ExternalPositionLease &operator=(const ExternalPositionLease &) = delete;

private:
#ifdef _WIN32
  HANDLE handle_{INVALID_HANDLE_VALUE};
#else
  int descriptor_{-1};
#endif
};

void managedPositions(const fs::path &root) {
  const std::string catalogue = "0123456789abcdef0123456789abcdef";
  const auto state = root / "managed-state";
  const auto original = root / "old-book.fb2";
  const auto moved = root / "new-book.fb2";
  const auto oldCanonical = fs::absolute(original).lexically_normal();
  write(original, "stable contents");
  PositionStore store(state);
  ReadingPosition first{{17, 0.5}, Alignment::LEFT, 90, true};
  first.sourceByteOffset = 37;
  store.save(original, first);
  fs::rename(original, moved);
  const std::vector<fs::path> aliases{oldCanonical};
  auto imported = store.loadManaged(moved, catalogue, 1, aliases);
  check(imported && imported->sourceByteOffset == 37, "missing-old-path legacy position not imported");
  check(store.loadManaged(moved, catalogue, 1)->sourceByteOffset == 37, "stable position not persisted");
  fs::path lockPath;
  for (const auto &entry : fs::directory_iterator(state)) {
    if (entry.path().extension() == ".lock") {
      lockPath = entry.path();
    }
  }
  check(!lockPath.empty(), "managed position lease sidecar missing");
  const auto versionSize = fs::file_size(moved);
  const auto versionTime = fs::last_write_time(moved);
  auto guardedStatePath = lockPath;
  guardedStatePath.replace_extension();
  const auto stableBeforeChange = read(guardedStatePath);

  write(moved, "different content with a different size");
  bool changedRejected = false;
  try {
    store.saveManaged(moved, catalogue, 1, ReadingPosition{{0, 0}}, versionSize,
                      static_cast<std::int64_t>(versionTime.time_since_epoch().count()));
  } catch (const ReaderError &) {
    changedRejected = true;
  }
  check(changedRejected && read(guardedStatePath) == stableBeforeChange,
        "expected-version save overwrote a valid mark after a source change");
  write(moved, "stable contents");
  fs::last_write_time(moved, versionTime + std::chrono::seconds(1));
  changedRejected = false;
  try {
    store.saveManaged(moved, catalogue, 1, first, versionSize,
                      static_cast<std::int64_t>(versionTime.time_since_epoch().count()));
  } catch (const ReaderError &) {
    changedRejected = true;
  }
  check(changedRejected && read(guardedStatePath) == stableBeforeChange,
        "expected-version save ignored a timestamp-only change");
  fs::last_write_time(moved, versionTime);

  {
    ExternalPositionLease external(lockPath);
    bool busy = false;
    try {
      store.saveManaged(moved, catalogue, 1, first);
    } catch (const ReaderError &error) {
      busy = error.code == ErrorCode::IO_ERROR;
    }
    check(busy, "managed save ignored an existing lease");
    busy = false;
    try {
      (void)store.loadManaged(moved, catalogue, 1);
    } catch (const ReaderError &error) {
      busy = error.code == ErrorCode::IO_ERROR;
    }
    check(busy, "managed load ignored an existing lease");
  }
  check(store.loadManaged(moved, catalogue, 1)->sourceByteOffset == 37, "lease contention modified managed position");
  auto stablePath = lockPath;
  stablePath.replace_extension();
  const auto stableData = read(stablePath);
  write(stablePath, "<broken");
  check(!store.loadManaged(moved, catalogue, 1, aliases), "corrupt stable state was replaced by legacy");
  check(read(stablePath) == "<broken", "corrupt stable state was overwritten");
  write(stablePath, stableData);

  PositionStore textStore(root / "managed-text");
  ReadingPosition text{{5, 0.75}, Alignment::CENTER, 80, false};
  text.textByteOffset = 1234;
  textStore.saveManaged(moved, catalogue, 1, text);
  const auto textLoaded = textStore.loadManaged(moved, catalogue, 1);
  check(textLoaded && textLoaded->textByteOffset == 1234 && textLoaded->alignment == Alignment::CENTER,
        "managed text byte position did not roundtrip");
  check(store.loadManaged(moved, catalogue, 1)->sourceByteOffset == 37, "representation namespaces shared a position");

  PositionStore imageStore(root / "managed-image");
  ReadingPosition generated{{6, 0.25}, Alignment::LEFT, 90, true};
  generated.generatedImageFraction = 32768;
  imageStore.saveManaged(moved, catalogue, 1, generated);
  const auto imageLoaded = imageStore.loadManaged(moved, catalogue, 1);
  check(imageLoaded && imageLoaded->generatedImageFraction == 32768,
        "managed generated image fraction did not roundtrip");

  PositionStore comicStore(root / "managed-comic");
  ReadingPosition comic{{9, 0.5}, Alignment::RIGHT, 100, true};
  comic.pageId = "chapter/page-12.png";
  comic.comicFingerprint = 9876;
  comic.pageView.fit = PageFit::WIDTH;
  comic.pageView.zoomPercent = 175;
  comic.pageView.offsetX = 22;
  comic.pageView.offsetY = 31;
  comicStore.saveManaged(moved, catalogue, 1, comic);
  const auto comicLoaded = comicStore.loadManaged(moved, catalogue, 1);
  check(comicLoaded && comicLoaded->pageId == comic.pageId && comicLoaded->comicFingerprint == 9876 &&
          comicLoaded->pageView.fit == PageFit::WIDTH && comicLoaded->pageView.zoomPercent == 175 &&
          comicLoaded->pageView.offsetX == 22 && comicLoaded->pageView.offsetY == 31,
        "managed comic position did not roundtrip");
  check(!store.loadManaged(moved, catalogue, 2), "publication IDs share positions");
  check(!store.loadManaged(moved, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 1), "catalogues share positions");
  write(original, "a different, longer book");
  check(!store.load(original), "replacement inherited a stale legacy position");
  auto updated = first;
  updated.sourceByteOffset = 42;
  store.saveManaged(moved, catalogue, 1, updated);
  check(store.loadManaged(moved, catalogue, 1, aliases)->sourceByteOffset == 42,
        "legacy state replaced the stable position");
  write(moved, "different length and content");
  check(!store.loadManaged(moved, catalogue, 1, aliases), "changed book accepted stable position");

  const auto conflictState = root / "conflicting-state";
  const auto a = root / "conflict-a.fb2";
  const auto b = root / "conflict-b.fb2";
  const auto c = root / "conflict-current.fb2";
  write(a, "same contents");
  fs::copy_file(a, b);
  fs::last_write_time(b, fs::last_write_time(a));
  PositionStore conflicts(conflictState);
  conflicts.save(a, first);
  conflicts.save(b, updated);
  fs::rename(b, c);
  const std::vector<fs::path> oldPaths{fs::absolute(a).lexically_normal(), fs::absolute(b).lexically_normal()};
  bool rejected = false;
  try {
    (void)conflicts.loadManaged(c, catalogue, 3, oldPaths);
  } catch (const ReaderError &) {
    rejected = true;
  }
  check(rejected, "conflicting aliases were merged");
  check(conflicts.load(a)->sourceByteOffset == 37, "conflict modified legacy position");
  check(!conflicts.loadManaged(c, catalogue, 3), "conflict created stable position");
}

void versionedBlockPositions(const fs::path &root) {
  const auto book = root / "versioned.fb2";
  const auto directory = root / "versioned-state";

  write(book, "unchanged versioned book");

  PositionStore store(directory);
  ReadingPosition original{{2, 0.375}, Alignment::CENTER, 72, false};

  original.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION;
  store.save(book, original);

  fs::path state;

  for (const auto &entry : fs::directory_iterator(directory)) {
    if (entry.path().extension() == ".xml")
      state = entry.path();
  }

  check(!state.empty(), "Version-six state file missing");

  for (unsigned kind = 0; kind != 5; ++kind) {
    auto position = original;

    if (kind == 1)
      position.textByteOffset = 123456789012345ULL;
    if (kind == 2)
      position.sourceByteOffset = 4294967313ULL;
    if (kind == 3)
      position.generatedImageFraction = 65536;
    if (kind == 4) {
      position.pageId = "chapter/004.png";
      position.comicFingerprint = 123456;
      position.pageView = {PageFit::WIDTH, 150, 11, 88};
    }

    store.save(book, position);

    const auto loaded = store.load(book);
    const auto xml = read(state);

    check(loaded && loaded->blockLayoutVersion == FB2_BLOCK_LAYOUT_VERSION &&
            loaded->anchor.block == position.anchor.block && loaded->anchor.fraction == position.anchor.fraction &&
            loaded->alignment == position.alignment && loaded->columns == position.columns &&
            loaded->images == position.images && loaded->textByteOffset == position.textByteOffset &&
            loaded->sourceByteOffset == position.sourceByteOffset &&
            loaded->generatedImageFraction == position.generatedImageFraction && loaded->pageId == position.pageId &&
            loaded->comicFingerprint == position.comicFingerprint && loaded->pageView.fit == position.pageView.fit &&
            loaded->pageView.zoomPercent == position.pageView.zoomPercent &&
            loaded->pageView.offsetX == position.pageView.offsetX &&
            loaded->pageView.offsetY == position.pageView.offsetY,
          "Version-six representation did not roundtrip exactly");
    check(xml.find("version=\"6\"") != std::string::npos && xml.find("block_layout=\"1\"") != std::string::npos,
          "Versioned positions need a new schema and explicit layout revision");

    const auto managed = store.loadManaged(book, "0123456789abcdef0123456789abcdef", 100 + kind);

    check(managed && managed->blockLayoutVersion == position.blockLayoutVersion &&
            managed->textByteOffset == position.textByteOffset &&
            managed->sourceByteOffset == position.sourceByteOffset &&
            managed->generatedImageFraction == position.generatedImageFraction && managed->pageId == position.pageId,
          "Managed legacy import discarded versioned coordinates");
  }

  auto exact = original;

  exact.textByteOffset = 0;
  store.save(book, exact);

  const auto exactXml = read(state);

  const auto zeroText = store.load(book);

  check(zeroText && zeroText->textByteOffset == 0, "Version-six zero byte coordinate was lost");

  const auto protectedMalformed = [&](const std::string &xml) {
    write(state, xml);

    for (const bool managed : {false, true}) {
      bool protectedError = false;

      try {
        const auto loaded =
          managed ? store.loadManaged(book, "0123456789abcdef0123456789abcdef", 1000) : store.load(book);

        if (!loaded) {
          // Simulate the destructive default-save path that must never follow recognized malformed v6.
          store.save(book, ReadingPosition{});
        }
      } catch (const ReaderError &error) {
        protectedError = error.code == ErrorCode::INVALID_DOCUMENT;
      }

      check(protectedError && read(state) == xml,
            "Malformed version-six state was treated as absence or overwritten by default autosave");
    }
  };

  for (const auto invalid : {"0", "-1", "4294967296", "2junk", ""}) {
    auto malformed = exactXml;

    replace(malformed, "block_layout=\"1\"", std::string("block_layout=\"") + invalid + "\"");
    protectedMalformed(malformed);
  }

  for (const auto &[before, after] : {std::pair{"position_kind=\"text\"", "position_kind=\"legacy\""},
                                      {"position_kind=\"text\"", "position_kind=\"source\""},
                                      {"position_kind=\"text\"", "position_kind=\"unknown\""},
                                      {"position_kind=\"text\"", ""},
                                      {"text_byte=\"0\"", ""},
                                      {"text_byte=\"0\"", "text_byte=\"0\" source_byte=\"0\""},
                                      {"text_byte=\"0\"", "text_byte=\"0\" generated_image_fraction=\"0\""}}) {
    auto malformed = exactXml;

    replace(malformed, before, after);
    protectedMalformed(malformed);
  }

  pugi::xml_document parsed;

  check(static_cast<bool>(parsed.load_buffer(exactXml.data(), exactXml.size())),
        "Cannot inspect valid version-six fixture");

  const auto record = parsed.child("position");
  const auto sizeAttribute = std::string("size=\"") + record.attribute("size").value() + "\"";
  const auto timeAttribute = std::string("mtime=\"") + record.attribute("mtime").value() + "\"";
  const auto sourceAttribute = std::string("source=\"") + record.attribute("source").value() + "\"";

  for (const auto &[before, after] : {std::pair{std::string("block=\"2\""), std::string("block=\"invalid\"")},
                                      {"fraction=\"0.375\"", "fraction=\"nan\""},
                                      {"alignment=\"1\"", "alignment=\"9\""},
                                      {"columns=\"72\"", "columns=\"9\""},
                                      {"images=\"0\"", "images=\"2\""},
                                      {"fit=\"0\"", "fit=\"3\""},
                                      {"zoom=\"100\"", "zoom=\"24\""},
                                      {"pan_x=\"0\"", "pan_x=\"-1\""},
                                      {"manifest=\"0\"", "manifest=\"bad\""},
                                      {"page=\"\"", ""},
                                      {"text_byte=\"0\"", "text_byte=\"invalid\""},
                                      {sizeAttribute, "size=\"invalid\""},
                                      {timeAttribute, "mtime=\"invalid\""},
                                      {sourceAttribute, ""},
                                      {sourceAttribute, "source=\"\""}}) {
    auto malformed = exactXml;

    replace(malformed, before, after);
    protectedMalformed(malformed);
  }

  auto truncated = exactXml;

  const auto terminator = truncated.rfind("/>");

  check(terminator != std::string::npos, "Version-six fixture needs its empty root terminator");
  truncated.erase(terminator + 1);
  protectedMalformed(truncated);

  for (const auto &[before, after] :
       {std::pair{sizeAttribute, std::string("size=\"") + std::to_string(fs::file_size(book) + 1) + "\""},
        {timeAttribute,
         std::string("mtime=\"") + std::to_string(fs::last_write_time(book).time_since_epoch().count() + 1) + "\""},
        {sourceAttribute, "source=\"another-source\""}}) {
    auto stale = exactXml;

    replace(stale, before, after);
    write(state, stale);
    check(!store.load(book) && read(state) == stale, "Valid stale fingerprint stopped behaving as missing state");
  }

  auto downgraded = exactXml;

  replace(downgraded, "version=\"6\"", "version=\"2\"");
  write(state, downgraded);
  check(!store.load(book), "Legacy schema accepted version-six attributes");

  exact.textByteOffset.reset();
  exact.generatedImageFraction = 0;
  store.save(book, exact);
  const auto zeroGenerated = store.load(book);

  check(zeroGenerated && zeroGenerated->generatedImageFraction == 0, "Version-six generated fraction zero was lost");

  auto future = original;

  future.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION + 1;
  store.save(book, future);

  const auto futureXml = read(state);
  const auto futureLoaded = store.load(book);

  check(futureLoaded.has_value(), "Unknown numbering revision was silently discarded before migration");

  Document document;

  document.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION;
  document.blocks.resize(6);
  document.legacyBlockIndices = {1, 3, 5};

  bool rejected = false;

  try {
    (void)migrateReadingPosition(*futureLoaded, document);
  } catch (const ReaderError &) {
    rejected = true;
  }

  check(rejected && read(state) == futureXml, "Unknown block revision was reset or overwritten");

  const auto a = root / "revision-a.fb2";
  const auto b = root / "revision-b.fb2";
  const auto moved = root / "revision-current.fb2";

  write(a, "same contents");
  fs::copy_file(a, b);
  fs::last_write_time(b, fs::last_write_time(a));

  PositionStore conflicts(root / "revision-conflicts");
  auto legacy = original;

  legacy.blockLayoutVersion = 0;
  conflicts.save(a, legacy);
  conflicts.save(b, original);

  const std::vector<fs::path> aliases{fs::canonical(a), fs::canonical(b)};

  fs::rename(b, moved);
  rejected = false;

  try {
    (void)conflicts.loadManaged(moved, "0123456789abcdef0123456789abcdef", 999, aliases);
  } catch (const ReaderError &) {
    rejected = true;
  }

  check(rejected && !conflicts.loadManaged(moved, "0123456789abcdef0123456789abcdef", 999),
        "Different block numbering revisions were treated as the same legacy position");
}

void blockPositionMigration() {
  for (const auto format : {BookFormat::FB2, BookFormat::FB2_ZIP}) {
    Document document;

    document.format = format;
    document.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION;
    document.blocks.resize(6);
    document.legacyBlockIndices = {1, 3, 5};

    for (unsigned kind = 0; kind != 4; ++kind) {
      ReadingPosition legacy{{1, 0.625}, Alignment::JUSTIFY, 72, false};

      if (kind == 1)
        legacy.textByteOffset = 4294967313ULL;
      if (kind == 2)
        legacy.sourceByteOffset = 123456789012345ULL;
      if (kind == 3)
        legacy.generatedImageFraction = 32768;

      const auto migrated = migrateReadingPosition(legacy, document);
      const auto repeated = migrateReadingPosition(migrated, document);

      check(migrated.anchor.block == 3 && migrated.anchor.fraction == legacy.anchor.fraction &&
              migrated.blockLayoutVersion == FB2_BLOCK_LAYOUT_VERSION && migrated.alignment == legacy.alignment &&
              migrated.columns == legacy.columns && migrated.images == legacy.images &&
              migrated.textByteOffset == legacy.textByteOffset &&
              migrated.sourceByteOffset == legacy.sourceByteOffset &&
              migrated.generatedImageFraction == legacy.generatedImageFraction && repeated.anchor.block == 3,
            "Exact FB2 legacy map changed coordinates or shifted a current position twice");
    }

    for (unsigned failure = 0; failure != 8; ++failure) {
      auto badDocument = document;
      ReadingPosition position{{1, 0.5}};

      if (failure == 0)
        position.anchor.block = document.legacyBlockIndices.size();
      if (failure == 1)
        badDocument.legacyBlockIndices = {1, 6, 7};
      if (failure == 2)
        badDocument.legacyBlockIndices = {1, 1, 5};
      if (failure == 3)
        badDocument.legacyBlockIndices = {3, 1, 5};
      if (failure == 4)
        position.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION + 1;
      if (failure == 5)
        badDocument.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION + 1;
      if (failure == 6) {
        position.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION;
        position.anchor.block = document.blocks.size();
      }
      if (failure == 7) {
        position.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION + 1;
        badDocument.blockLayoutVersion = position.blockLayoutVersion;
      }


      bool rejected = false;

      try {
        (void)migrateReadingPosition(position, badDocument);
      } catch (const ReaderError &) {
        rejected = true;
      }

      check(rejected, "Invalid block migration map, revision or range accepted");
    }

    ReadingPosition cover{{0, 0}};

    cover.blockLayoutVersion = document.blockLayoutVersion;
    check(migrateReadingPosition(cover, document).anchor.block == 0, "New-layout cover was shifted through legacy map");
  }

  Document plain;

  plain.format = BookFormat::TEXT;
  plain.blocks.resize(1);

  ReadingPosition legacy{{42, 0.5}};

  check(migrateReadingPosition(legacy, plain).anchor.block == 42,
        "Unversioned other formats lost their historical range handling");

  plain.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION;
  bool rejected = false;

  try {
    (void)migrateReadingPosition(legacy, plain);
  } catch (const ReaderError &) {
    rejected = true;
  }

  check(rejected, "FB2-only migration was applied to another format");
}

int main() {
  auto root = fs::temp_directory_path() /
              ("reader-position-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

  try {
    fs::create_directories(root);
    // Match store-registered paths even when TEMP uses a Windows short-name alias.
    root = fs::canonical(root);
    managedPositions(root);
    versionedBlockPositions(root);
    blockPositionMigration();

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
