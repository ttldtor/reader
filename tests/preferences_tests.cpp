// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/page_layout.hpp"
#include "reader/preferences.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using namespace reader;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-preferences-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create private preference fixtures");
  }

  ~Fixtures() {
    std::error_code error;
    fs::remove_all(root, error);
  }

  fs::path root;
};

void write(const fs::path &path, std::string_view text) {
  std::ofstream output(path, std::ios::binary);
  output.write(text.data(), static_cast<std::streamsize>(text.size()));
  check(static_cast<bool>(output), "Cannot write preference fixture");
}

std::string read(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

template <typename F> void rejects(F action, ErrorCode code) {
  try {
    action();
  } catch (const ReaderError &error) {
    check(error.code == code, "Preference failure has wrong error code");
    return;
  }

  throw std::runtime_error("Invalid preference was accepted");
}

void preferences(const fs::path &root) {
  const auto state = root / "state";
  const auto path = state / "preferences.xml";
  ThemePreferenceStore store(state);

  check(!store.load(), "Missing preferences should be absent");
  check(!fs::exists(state), "Reading missing preferences created a directory");

  for (const auto mode : {ThemeMode::AUTO, ThemeMode::LIGHT, ThemeMode::DARK, ThemeMode::PAPER, ThemeMode::MIDNIGHT}) {
    store.save(mode);
    check(ThemePreferenceStore(state).load() == mode, "Theme preference did not round-trip");
  }

  const auto valid = read(path);
  rejects(
    [&] {
      store.save(static_cast<ThemeMode>(99));
    },
    ErrorCode::INVALID_DOCUMENT);
  check(read(path) == valid, "Invalid mode changed the existing file");

  write(path, "<?xml version=\"1.0\"?>\n  <preferences version=\"1\" theme=\"light\"> \n </preferences>\n");
  check(store.load() == ThemeMode::LIGHT, "Valid XML declaration and whitespace were rejected");

  for (const auto xml :
       {"", "<preferences", "<preferences version=\"2\" theme=\"dark\"/>",
        "<preferences version=\"1\" theme=\"unknown\"/>", "<preferences version=\"1\" theme=\"dark\" theme=\"light\"/>",
        "<preferences version=\"1\" theme=\"dark\"><child/></preferences>",
        "<preferences version=\"1\" theme=\"dark\"/><extra/>", "<extra/><preferences version=\"1\" theme=\"light\"/>",
        "junk<preferences version=\"1\" theme=\"light\"/>", "<preferences version=\"1\" theme=\"light\"/>junk",
        "<preferences version=\"1\" theme=\"dark\"/><preferences version=\"1\" theme=\"light\"/>"}) {
    write(path, xml);
    rejects(
      [&] {
        static_cast<void>(store.load());
      },
      ErrorCode::INVALID_DOCUMENT);
  }

  write(path, std::string(4097, 'x'));
  rejects(
    [&] {
      static_cast<void>(store.load());
    },
    ErrorCode::LIMIT_EXCEEDED);

  const auto blocked = root / "blocked";
  fs::create_directory(blocked);
  fs::create_directory(blocked / "preferences.xml");
  write(blocked / "preferences.xml" / "sentinel", "keep");
  rejects(
    [&] {
      ThemePreferenceStore(blocked).save(ThemeMode::LIGHT);
    },
    ErrorCode::IO_ERROR);
  check(read(blocked / "preferences.xml" / "sentinel") == "keep", "Failed replacement destroyed the old target");

  for (const auto &entry : fs::directory_iterator(blocked)) {
    check(entry.path().filename() == "preferences.xml", "Failed replacement leaked a temporary file");
  }
}

void pageLayouts(const fs::path &root) {
  const auto state = root / "layout-state";
  const auto path = state / "layout-selection.xml";
  PageLayoutPreferenceStore store(state);

  check(!store.load() && !fs::exists(state), "Missing layout preference must not create state");

  for (const auto layout : {PageLayout::ONE_PAGE, PageLayout::TWO_PAGES}) {
    store.save(layout);
    check(PageLayoutPreferenceStore(state).load() == layout, "Layout selection did not round-trip");
  }

  const auto valid = read(path);

  rejects(
    [&] {
      store.save(static_cast<PageLayout>(99));
    },
    ErrorCode::INVALID_DOCUMENT);
  check(read(path) == valid, "Invalid layout must preserve the previous selection");
  write(path, "<?xml version=\"1.0\"?>\n <reading-layout version=\"1\" mode=\"two-pages\"> \n </reading-layout>\n");
  check(store.load() == PageLayout::TWO_PAGES, "Layout XML declaration and whitespace should be accepted");

  for (const auto xml : {"", "<reading-layout", "<reading-layout version=\"2\" mode=\"two-pages\"/>",
                         "<reading-layout version=\"1\" mode=\"other\"/>",
                         "<reading-layout version=\"1\" mode=\"one-page\" mode=\"two-pages\"/>",
                         "<reading-layout version=\"1\" mode=\"one-page\" extra=\"x\"/>",
                         "<reading-layout version=\"1\" mode=\"one-page\"><child/></reading-layout>",
                         "<reading-layout version=\"1\" mode=\"one-page\"/><extra/>",
                         "junk<reading-layout version=\"1\" mode=\"one-page\"/>"}) {
    write(path, xml);
    rejects(
      [&] {
        static_cast<void>(store.load());
      },
      ErrorCode::INVALID_DOCUMENT);
  }

  write(path, std::string(4097, 'x'));
  rejects(
    [&] {
      static_cast<void>(store.load());
    },
    ErrorCode::LIMIT_EXCEEDED);
  const auto blocked = root / "blocked-layout";

  fs::create_directory(blocked);
  fs::create_directory(blocked / "layout-selection.xml");
  write(blocked / "layout-selection.xml" / "sentinel", "keep");
  rejects(
    [&] {
      PageLayoutPreferenceStore(blocked).save(PageLayout::TWO_PAGES);
    },
    ErrorCode::IO_ERROR);
  check(read(blocked / "layout-selection.xml" / "sentinel") == "keep", "Failed layout save destroyed old target");

  for (const auto &entry : fs::directory_iterator(blocked)) {
    check(entry.path().filename() == "layout-selection.xml", "Failed layout save leaked a temporary file");
  }
}

void documentViewPreferences(const fs::path &root) {
  const auto state = root / "view-state";
  const auto path = state / "view-options.xml";
  DocumentViewPreferenceStore store(state);

  check(!store.load() && !fs::exists(state), "Missing view preference must not create state");
  for (const bool lines : {false, true}) {
    for (const bool marker : {false, true}) {
      const DocumentViewPreferences expected{lines, marker};
      store.save(expected);
      check(DocumentViewPreferenceStore(state).load() == expected, "View preferences did not round-trip");
    }
  }

  for (const auto reading : {ReadingWidthMode::COLUMN, ReadingWidthMode::FULL_WIDTH}) {
    for (const auto source : {SourceWidthMode::COLUMN, SourceWidthMode::FULL_WIDTH, SourceWidthMode::NO_WRAP}) {
      const DocumentViewPreferences expected{true, false, reading, source};
      store.save(expected);
      check(store.load() == expected, "Independent width choices did not round-trip");
    }
  }

  for (const auto formula : {GraphicFont::SERIF, GraphicFont::SANS, GraphicFont::MONO}) {
    for (const auto labels : {GraphicFont::SERIF, GraphicFont::SANS, GraphicFont::MONO}) {
      DocumentViewPreferences expected{true, false, ReadingWidthMode::FULL_WIDTH, SourceWidthMode::NO_WRAP};

      expected.formulaFont = formula;
      expected.labelFont = labels;
      store.save(expected);
      check(DocumentViewPreferenceStore(state).load() == expected, "Independent font choices did not round-trip");
    }
  }

  const auto valid = read(path);
  for (const bool formula : {true, false}) {
    auto invalid = *store.load();

    (formula ? invalid.formulaFont : invalid.labelFont) = static_cast<GraphicFont>(99);
    rejects(
      [&] {
        store.save(invalid);
      },
      ErrorCode::INVALID_DOCUMENT);
    check(read(path) == valid, "Invalid font changed the existing preference");
  }

  rejects(
    [&] {
      store.save({false, false, static_cast<ReadingWidthMode>(99), SourceWidthMode::COLUMN});
    },
    ErrorCode::INVALID_DOCUMENT);
  rejects(
    [&] {
      store.save({false, false, ReadingWidthMode::COLUMN, static_cast<SourceWidthMode>(99)});
    },
    ErrorCode::INVALID_DOCUMENT);
  check(read(path) == valid, "Invalid width mode changed the existing preference");

  write(path, "<?xml version=\"1.0\"?>\n <document-view version=\"1\" source-line-numbers=\"true\" "
              "reading-focus-marker=\"false\"> \n </document-view>\n");
  check(store.load() == DocumentViewPreferences{true, false}, "Valid view preference XML was rejected");
  store.save(*store.load());
  check(read(path).find("version=\"3\"") != std::string::npos &&
          store.load() == DocumentViewPreferences{true, false, ReadingWidthMode::COLUMN, SourceWidthMode::FULL_WIDTH},
        "Version 1 migration did not preserve flags and default widths");
  write(path, "<document-view version=\"2\" source-line-numbers=\"false\" reading-focus-marker=\"true\" "
              "reading-width=\"full-width\" source-width=\"no-wrap\"/>");
  const DocumentViewPreferences old{false, true, ReadingWidthMode::FULL_WIDTH, SourceWidthMode::NO_WRAP};
  check(store.load() == old, "Version 2 migration did not preserve choices and original Serif defaults");
  store.save(*store.load());
  check(store.load() == old, "Version 2 migration did not round-trip through version 3");

  const std::string fontXml =
    "<document-view version=\"3\" source-line-numbers=\"false\" reading-focus-marker=\"true\" "
    "reading-width=\"full-width\" source-width=\"no-wrap\" ";
  for (const auto attributes :
       {"formula-font=\"other\" label-font=\"serif\"", "formula-font=\"serif\" label-font=\"other\"",
        "formula-font=\"serif\"", "formula-font=\"serif\" formula-font=\"mono\" label-font=\"sans\"",
        "formula-font=\"mono\" label-font=\"sans\" label-font=\"serif\""}) {
    write(path, fontXml + attributes + "/>");
    rejects(
      [&] {
        static_cast<void>(store.load());
      },
      ErrorCode::INVALID_DOCUMENT);
  }

  for (const auto xml :
       {"", "<document-view",
        "<document-view version=\"2\" source-line-numbers=\"true\" reading-focus-marker=\"false\"/>",
        "<document-view version=\"3\" source-line-numbers=\"true\" reading-focus-marker=\"false\"/>",
        "<document-view version=\"1\" source-line-numbers=\"true\" reading-focus-marker=\"false\" "
        "reading-width=\"column\"/>",
        "<document-view version=\"2\" source-line-numbers=\"true\" reading-focus-marker=\"false\" "
        "reading-width=\"no-wrap\" source-width=\"column\"/>",
        "<document-view version=\"2\" source-line-numbers=\"true\" reading-focus-marker=\"false\" "
        "reading-width=\"column\" source-width=\"other\"/>",
        "<document-view version=\"2\" source-line-numbers=\"true\" reading-focus-marker=\"false\" "
        "reading-width=\"column\" reading-width=\"column\" source-width=\"column\"/>",
        "<document-view version=\"1\" source-line-numbers=\"other\" reading-focus-marker=\"false\"/>",
        "<document-view version=\"1\" source-line-numbers=\"true\" reading-focus-marker=\"other\"/>",
        "<document-view version=\"1\" source-line-numbers=\"true\"/>",
        "<document-view version=\"1\" source-line-numbers=\"true\" source-line-numbers=\"false\" "
        "reading-focus-marker=\"false\"/>",
        "<document-view version=\"1\" source-line-numbers=\"true\" reading-focus-marker=\"false\" extra=\"x\"/>",
        "<document-view version=\"1\" source-line-numbers=\"true\" "
        "reading-focus-marker=\"false\"><child/></document-view>",
        "<document-view version=\"1\" source-line-numbers=\"true\" reading-focus-marker=\"false\"/><extra/>"}) {
    write(path, xml);
    rejects(
      [&] {
        static_cast<void>(store.load());
      },
      ErrorCode::INVALID_DOCUMENT);
  }

  write(path, std::string(4097, 'x'));
  rejects(
    [&] {
      static_cast<void>(store.load());
    },
    ErrorCode::LIMIT_EXCEEDED);

  const auto blocked = root / "blocked-view";
  fs::create_directory(blocked);
  fs::create_directory(blocked / "view-options.xml");
  write(blocked / "view-options.xml" / "sentinel", "keep");
  rejects(
    [&] {
      DocumentViewPreferenceStore(blocked).save({true, true});
    },
    ErrorCode::IO_ERROR);
  check(read(blocked / "view-options.xml" / "sentinel") == "keep", "Failed view save destroyed old target");
  for (const auto &entry : fs::directory_iterator(blocked)) {
    check(entry.path().filename() == "view-options.xml", "Failed view save leaked a temporary file");
  }
}

void bookStylePreferences(const fs::path &root) {
  const auto state = root / "book-style-state";
  const auto path = state / "book-style.xml";
  BookStylePreferenceStore store(state);
  const BookStylePreferences defaults;

  check(defaults.enabled && defaults.firstLineCells == 3 && defaults.paragraphGapRows == 1 &&
          defaults.headingGapRows == 1 && defaults.alignment == Alignment::JUSTIFY &&
          defaults.hyphenation == HyphenationMode::AUTO,
        "Unexpected book style defaults");
  check(!store.load() && !fs::exists(state), "Missing book style must not create state");

  for (const auto alignment : {Alignment::LEFT, Alignment::CENTER, Alignment::RIGHT, Alignment::JUSTIFY}) {
    for (const auto hyphenation :
         {HyphenationMode::OFF, HyphenationMode::AUTO, HyphenationMode::RUSSIAN, HyphenationMode::ENGLISH}) {
      const BookStylePreferences expected{false, 0, 0, 0, alignment, hyphenation};

      store.save(expected);
      check(store.load() == expected, "Zero book style values did not round-trip");
    }
  }

  const BookStylePreferences maximum{true, 8, 2, 3, Alignment::JUSTIFY, HyphenationMode::AUTO};
  store.save(maximum);
  check(BookStylePreferenceStore(state).load() == maximum, "Maximum book style values did not round-trip");

  const auto valid = read(path);
  for (const BookStylePreferences invalid :
       {BookStylePreferences{true, 9, 1, 1, Alignment::LEFT, HyphenationMode::AUTO},
        BookStylePreferences{true, 3, 3, 1, Alignment::LEFT, HyphenationMode::AUTO},
        BookStylePreferences{true, 3, 1, 4, Alignment::LEFT, HyphenationMode::AUTO},
        BookStylePreferences{true, 3, 1, 1, static_cast<Alignment>(99), HyphenationMode::AUTO},
        BookStylePreferences{true, 3, 1, 1, Alignment::LEFT, static_cast<HyphenationMode>(99)}}) {
    rejects(
      [&] {
        store.save(invalid);
      },
      ErrorCode::INVALID_DOCUMENT);
    check(read(path) == valid, "Invalid book style changed the existing file");
  }

  const std::string common = "<book-style version=\"1\" enabled=\"true\" first-line-cells=\"3\" "
                             "paragraph-gap-rows=\"1\" heading-gap-rows=\"1\" alignment=\"justify\" ";
  for (const auto xml :
       {std::string{}, std::string{"<book-style"}, common + "hyphenation=\"auto\" extra=\"x\"/>",
        common + "hyphenation=\"auto\" hyphenation=\"off\"/>", common + "hyphenation=\"unknown\"/>", common + "/>",
        common + "hyphenation=\"auto\"><child/></book-style>", common + "hyphenation=\"auto\"/><extra/>",
        std::string{"<book-style version=\"1\" enabled=\"true\" first-line-cells=\"9\" "
                    "paragraph-gap-rows=\"1\" heading-gap-rows=\"1\" alignment=\"justify\" hyphenation=\"auto\"/>"},
        std::string{"<book-style version=\"1\" enabled=\"true\" first-line-cells=\"-1\" "
                    "paragraph-gap-rows=\"1\" heading-gap-rows=\"1\" alignment=\"justify\" hyphenation=\"auto\"/>"}}) {
    write(path, xml);
    rejects(
      [&] {
        static_cast<void>(store.load());
      },
      ErrorCode::INVALID_DOCUMENT);
  }

  write(path, std::string(4097, 'x'));
  rejects(
    [&] {
      static_cast<void>(store.load());
    },
    ErrorCode::LIMIT_EXCEEDED);

  const auto blocked = root / "blocked-book-style";
  fs::create_directory(blocked);
  fs::create_directory(blocked / "book-style.xml");
  write(blocked / "book-style.xml" / "sentinel", "keep");
  rejects(
    [&] {
      BookStylePreferenceStore(blocked).save(defaults);
    },
    ErrorCode::IO_ERROR);
  check(read(blocked / "book-style.xml" / "sentinel") == "keep", "Failed book style save destroyed old target");
  for (const auto &entry : fs::directory_iterator(blocked)) {
    check(entry.path().filename() == "book-style.xml", "Failed book style save leaked a temporary file");
  }
}
} // namespace

int main() {
  try {
    Fixtures fixture;
    preferences(fixture.root);
    pageLayouts(fixture.root);
    documentViewPreferences(fixture.root);
    bookStylePreferences(fixture.root);
    std::cout << "Theme preferences, bounds and atomic failure preservation passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
