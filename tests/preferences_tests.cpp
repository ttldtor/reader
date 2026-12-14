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
} // namespace

int main() {
  try {
    Fixtures fixture;
    preferences(fixture.root);
    pageLayouts(fixture.root);
    std::cout << "Theme preferences, bounds and atomic failure preservation passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
