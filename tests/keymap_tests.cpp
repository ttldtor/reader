// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/document.hpp"
#include "reader/keymap.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace {
using namespace reader;
using enum KeymapContext;
using portals::InputEvent;
using portals::InputKey;
using portals::KeyAction;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

InputEvent character(char32_t scalar, bool shift = false, bool control = false, bool alt = false,
                     KeyAction action = KeyAction::PRESS) {
  portals::InputModifiers modifiers;

  modifiers.shift = shift;
  modifiers.control = control;
  modifiers.alt = alt;

  return portals::KeyEvent{InputKey::CHARACTER, scalar, modifiers, action};
}

InputEvent named(InputKey key, KeyAction action = KeyAction::PRESS) {
  return portals::KeyEvent{key, 0, {}, action};
}

void command(ReaderKeymap &map, const InputEvent &event, std::string_view expected, KeymapContext context = READING,
             Clock::time_point now = Clock::time_point{}) {
  const auto result = map.feed(event, context, now);

  check(result.consumed && result.command == expected, "Wrong keymap command");
}

void unhandled(ReaderKeymap &map, const InputEvent &event, KeymapContext context = READING,
               Clock::time_point now = Clock::time_point{}) {
  const auto result = map.feed(event, context, now);

  check(!result.consumed && result.command.empty(), "Unexpected keymap consumption");
}

class Fixtures {
public:
  Fixtures()
      : directory_(std::filesystem::temp_directory_path() /
                   ("reader-keymap-" + std::to_string(Clock::now().time_since_epoch().count()))) {
    check(std::filesystem::create_directory(directory_), "Cannot create private keymap fixture directory");
  }

  ~Fixtures() {
    std::error_code ignored;

    std::filesystem::remove_all(directory_, ignored);
  }

  std::filesystem::path write(std::string_view text) {
    const auto path = directory_ / "keymap.xml";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);

    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.close();
    check(static_cast<bool>(output), "Cannot write keymap fixture");

    return path;
  }

  ReaderKeymap load(std::string_view text) {
    return ReaderKeymap::load(write(text));
  }

private:
  std::filesystem::path directory_;
};

std::string xml(std::string_view children, std::string_view profile = "standard", std::string_view timeout = "1000") {
  return "<keymap version=\"1\" profile=\"" + std::string(profile) + "\" timeout-ms=\"" + std::string(timeout) + "\">" +
         std::string(children) + "</keymap>";
}

void rejects(Fixtures &fixtures, std::string_view text, ErrorCode expected = ErrorCode::INVALID_DOCUMENT) {
  try {
    const auto unused = fixtures.load(text);
    (void)unused;
  } catch (const ReaderError &error) {
    check(error.code == expected, "Wrong keymap error category");
    check(std::string_view(error.what()).starts_with("Keymap:"), "Keymap diagnostic lost its source");

    return;
  }

  throw std::runtime_error("Invalid keymap was accepted");
}

void standardProfile() {
  check(parseKeymapProfile("standard") == KeymapProfile::STANDARD && parseKeymapProfile("vim") == KeymapProfile::VIM &&
          parseKeymapProfile("emacs") == KeymapProfile::EMACS && !parseKeymapProfile("Vim"),
        "Profile names are not strict lowercase");
  check(keymapProfileName(KeymapProfile::EMACS) == "emacs", "Wrong profile persistence name");

  ReaderKeymap map;

  command(map, named(InputKey::F2), "commands", GLOBAL);
  command(map, named(InputKey::F11), "reload-keymap", GLOBAL);
  command(map, named(InputKey::DOWN), "down");
  command(map, named(InputKey::PAGE_DOWN), "next-page");
  command(map, character(U' '), "scroll-page");
  command(map, character(U'+', true), "zoom-in");
  command(map, character(U'='), "zoom-in");
  command(map, character(U'-'), "zoom-out");
  command(map, named(InputKey::ENTER), "follow", LIST);
  command(map, character(U'f', false, true), "find", GLOBAL);
  command(map, character(U'e', false, false, true), "text-encoding", GLOBAL);
  command(map, named(InputKey::F10), "quit", GLOBAL);
  unhandled(map, character(U' '), LIST);
  unhandled(map, character(U'+'), LIST);
  unhandled(map, named(InputKey::DOWN), GLOBAL);
  unhandled(map, named(InputKey::TAB));
  unhandled(map, named(InputKey::ESCAPE));
  check(map.label("read") == map.label("commands") && map.label("read") == "F2", "Read caption alias failed");
  check(map.label("quit", GLOBAL) == "F10 / Ctrl+Q / Ctrl+C", "Quit label omits effective alternatives");
}

void bookmarks() {
  for (const auto profile : {KeymapProfile::STANDARD, KeymapProfile::VIM, KeymapProfile::EMACS}) {
    ReaderKeymap map(profile);

    command(map, character(U'd', false, true), "bookmark-add");
    unhandled(map, character(U'd', false, true), GLOBAL);
    const auto repeat = map.feed(character(U'd', false, true, false, KeyAction::REPEAT), READING);

    check(repeat.consumed && repeat.command.empty(), "Holding Ctrl+D must not add duplicate bookmarks");
    command(map, character(U'b', false, false, true), "bookmarks", GLOBAL);
    check(map.label("bookmark-add") == "Ctrl+D" && map.label("bookmarks") == "Alt+B",
          "Bookmark commands must retain discoverable configurable labels");
  }

  ReaderKeymap vim(KeymapProfile::VIM);

  command(vim, character(U'b', false, true), "previous-page");
}

void delimitedView(Fixtures &fixtures) {
  const InputEvent toggle = portals::KeyEvent{InputKey::F4, 0, {.shift = true}};

  for (const auto profile : {KeymapProfile::STANDARD, KeymapProfile::VIM, KeymapProfile::EMACS}) {
    ReaderKeymap map(profile);

    command(map, toggle, "delimited-view", GLOBAL);
    command(map, named(InputKey::F4), "contents", GLOBAL);
    check(map.label("delimited-view") == "Shift+F4", "View switching must expose its exact default gesture");
  }

  auto custom = fixtures.load(xml("<bind command=\"delimited-view\" context=\"global\" keys=\"Alt+T\"/>"));

  command(custom, character(U't', false, false, true), "delimited-view", GLOBAL);
  unhandled(custom, toggle, GLOBAL);
}

void widthMode(Fixtures &fixtures) {
  const InputEvent toggle = portals::KeyEvent{InputKey::F5, 0, {.shift = true}};

  for (const auto profile : {KeymapProfile::STANDARD, KeymapProfile::VIM, KeymapProfile::EMACS}) {
    ReaderKeymap map(profile);

    command(map, toggle, "width-mode", GLOBAL);
    command(map, named(InputKey::F5), "alignment", GLOBAL);
    command(map, named(InputKey::F6), "next-link", GLOBAL);
    command(map, portals::KeyEvent{InputKey::F6, 0, {.shift = true}}, "previous-link", GLOBAL);
    command(map, named(InputKey::F8), "page-fit", GLOBAL);
    check(map.label("width-mode") == "Shift+F5", "Width command must expose its default gesture");
  }

  auto custom = fixtures.load(xml("<bind command=\"width-mode\" context=\"global\" keys=\"Alt+W\"/>"));

  command(custom, character(U'w', false, false, true), "width-mode", GLOBAL);
  unhandled(custom, toggle, GLOBAL);
}

void vimProfile() {
  ReaderKeymap map(KeymapProfile::VIM);

  command(map, character(U'j'), "down");
  command(map, portals::TextInputEvent{U'k'}, "up", LIST);
  command(map, character(U'f', false, true), "next-page");
  unhandled(map, character(U'f', false, true), GLOBAL);
  command(map, character(U'/'), "find");
  command(map, character(U'n'), "find-next");
  command(map, character(U'N'), "find-previous");
  command(map, character(U'N', true), "find-previous");
  command(map, character(U'G'), "ending");
  command(map, character(U'G', true), "ending");
  command(map, character(U'g'), "");
  command(map, character(U'g'), "beginning");
  unhandled(map, character(U'J'));

  for (const auto scalar : {U'j', U'k', U'g', U'G', U'/', U'n', U'N', U' '}) {
    unhandled(map, character(scalar), GLOBAL);
  }

  check(map.label("beginning") == "Home / g g", "Sequence label is not human readable");
}

void emacsProfile() {
  ReaderKeymap map(KeymapProfile::EMACS);

  command(map, character(U'n', false, true), "down");
  command(map, character(U'p', false, true), "up", LIST);
  command(map, character(U'v', false, true), "next-page");
  command(map, character(U'v', false, false, true), "previous-page");
  command(map, character(U'<', true, false, true), "beginning");
  command(map, character(U'>', true, false, true), "ending");
  command(map, character(U'<', false, false, true), "beginning");
  command(map, character(U's', false, true), "find");
  command(map, character(U'r', false, true), "find-previous");
  unhandled(map, character(U's', false, true), GLOBAL);
  unhandled(map, character(U'r', false, true), GLOBAL);
  unhandled(map, character(U'c', false, true), GLOBAL);
  command(map, character(U'x', false, true), "", GLOBAL);
  command(map, character(U'f', false, true), "open", GLOBAL);
  command(map, character(U'x', false, true), "", GLOBAL);
  command(map, character(U'c', false, true), "quit", GLOBAL);
  check(map.label("open", GLOBAL) == "Ctrl+X Ctrl+F", "Emacs sequence label failed");
}

void pendingLifecycle(Fixtures &fixtures) {
  auto map = fixtures.load(xml("", "vim", "100"));
  const auto start = Clock::time_point{};

  command(map, character(U'g'), "", READING, start);
  command(map, character(U'g'), "", READING, start + 100ms);
  command(map, character(U'g'), "beginning", READING, start + 101ms);

  command(map, character(U'g'), "", READING, start + 200ms);
  command(map, character(U'j'), "", READING, start + 201ms);
  command(map, character(U'j'), "down", READING, start + 202ms);

  command(map, character(U'g'), "");
  command(map, named(InputKey::ESCAPE), "");
  unhandled(map, named(InputKey::ESCAPE));

  command(map, character(U'g'), "");
  command(map, character(U'j'), "down", LIST);
  command(map, character(U'g'), "");
  unhandled(map, portals::MouseInputEvent{});
  command(map, character(U'g'), "");
  map.reset();
  command(map, character(U'g'), "");
  unhandled(map, portals::PasteInputEvent{});
  command(map, character(U'g'), "");
  unhandled(map, portals::InputIssue{});
  command(map, character(U'g'), "");
  unhandled(map, portals::InputProbeCandidate{});
  command(map, character(U'g'), "");
  command(map, named(InputKey::F10), "quit");
  command(map, character(U'j'), "down");
}

void nativeActions() {
  ReaderKeymap map(KeymapProfile::VIM);

  command(map, character(U'j', false, false, false, KeyAction::REPEAT), "down");
  unhandled(map, character(U'g', false, false, false, KeyAction::REPEAT));
  command(map, character(U'g'), "");
  command(map, character(U'g', false, false, false, KeyAction::REPEAT), "");
  unhandled(map, character(U'g', false, false, false, KeyAction::RELEASE));
  command(map, character(U'g'), "beginning");
  command(map, named(InputKey::F10, KeyAction::REPEAT), "");
  command(map, character(U'q', false, true, false, KeyAction::REPEAT), "");
  unhandled(map, named(InputKey::F10, KeyAction::RELEASE));
}

void owningValue() {
  static_assert(!std::is_nothrow_move_constructible_v<ReaderKeymap>);
  static_assert(std::is_nothrow_move_assignable_v<ReaderKeymap>);
  ReaderKeymap original(KeymapProfile::VIM);

  command(original, character(U'g'), "");

  ReaderKeymap copied(original);
  ReaderKeymap moved(std::move(copied));

  command(moved, character(U'g'), "beginning");
  command(original, character(U'g'), "beginning");
  command(original, character(U'g'), "");

  ReaderKeymap assigned;

  assigned = original;
  original.reset();
  command(assigned, character(U'g'), "beginning");

  ReaderKeymap emacs(KeymapProfile::EMACS);

  command(emacs, character(U'x', false, true), "", GLOBAL);
  assigned = std::move(emacs);
  command(assigned, character(U'f', false, true), "open", GLOBAL);
  assigned = assigned;
  command(assigned, character(U's', false, true), "find");
}

void configuration(Fixtures &fixtures) {
  auto map = fixtures.load(xml("<bind command=\"down\" context=\"reading\" keys=\"z | Down\"/>"
                               "<unbind command=\"quit\" context=\"global\"/>"
                               "<unbind command=\"library\" context=\"global\"/>"
                               "<bind command=\"read\" context=\"global\" keys=\"F1\"/>",
                               "vim"));

  unhandled(map, character(U'j'));
  command(map, character(U'z'), "down");
  command(map, named(InputKey::DOWN), "down");
  command(map, character(U'j'), "down", LIST);
  unhandled(map, named(InputKey::F2), GLOBAL);
  command(map, named(InputKey::F1), "commands", GLOBAL);
  command(map, named(InputKey::F10), "quit", GLOBAL);
  unhandled(map, character(U'q', false, true), GLOBAL);
  check(map.label("quit") == "F10" && map.label("down") == "z / Down", "Overrides did not replace whole binding");

  const auto snapshot = map.label("down");

  try {
    map = fixtures.load(xml("<bind command=\"down\" context=\"reading\" keys=\"F2\"/>"));
    throw std::runtime_error("Conflicting replacement accepted");
  } catch (const ReaderError &) {
    check(map.profile() == KeymapProfile::VIM && map.label("down") == snapshot, "Failed load modified existing map");
    command(map, character(U'z'), "down");
  }

  auto comments = fixtures.load("<?xml version=\"1.0\" encoding=\"UTF-8\"?><!--config-->" + xml("<!--bindings-->"));

  command(comments, named(InputKey::F2), "commands");

  auto contexts = fixtures.load(xml("<bind command=\"down\" context=\"reading\" keys=\"z\"/>"
                                    "<bind command=\"up\" context=\"list\" keys=\"z\"/>"));

  command(contexts, character(U'z'), "down");
  command(contexts, character(U'z'), "up", LIST);
  unhandled(contexts, character(U'z'), GLOBAL);

  auto tabs = fixtures.load(xml("<bind command=\"down\" context=\"reading\" keys=\"Ctrl+Tab, Ctrl+Tab\"/>"));
  portals::InputModifiers control;

  control.control = true;
  const InputEvent controlTab = portals::KeyEvent{InputKey::TAB, 0, control};

  command(tabs, controlTab, "");
  command(tabs, controlTab, "down");

  auto maximums = fixtures.load(xml(
    "<bind command=\"down\" context=\"reading\" keys=\"a,b,c,d | e | f | h | i | j | l | m\"/>", "standard", "5000"));

  command(maximums, character(U'a'), "");
  command(maximums, character(U'b'), "");
  command(maximums, character(U'c'), "");
  command(maximums, character(U'd'), "down");

  const auto owned = maximums.feed(character(U'm'), READING);

  maximums = ReaderKeymap{};
  check(owned.consumed && owned.command == "down", "Dispatch result borrowed keymap storage");

  auto fullSize = xml("");

  fullSize.resize(64 * 1024, ' ');
  auto maximumFile = fixtures.load(fullSize);

  command(maximumFile, named(InputKey::F2), "commands");
}

void invalidConfiguration(Fixtures &fixtures) {
  for (const auto keys : {"Ctrl+H", "Ctrl+I", "Ctrl+M", "Ctrl+[", "Tab", "Shift+Tab", "Escape", "F10", "Ctrl+F10",
                          "x, F10", "g | g, g", "g | Shift+G", "g,,g", "Ctrl+X+F", "Ctrl++", "é", "g |"}) {
    rejects(fixtures, xml("<bind command=\"down\" context=\"reading\" keys=\"" + std::string(keys) + "\"/>"));
  }

  for (const auto children :
       {"<bind command=\"down\" context=\"reading\" keys=\"F2\"/>",
        "<bind command=\"down\" context=\"reading\" keys=\"Up\"/>",
        "<bind command=\"down\" context=\"global\" keys=\"Home, a\"/>",
        "<bind command=\"down\" context=\"global\" keys=\"F1\"/><bind command=\"up\" context=\"list\" keys=\"F1, z\"/>",
        "<bind command=\"down\" context=\"reading\" keys=\"Ctrl+E\"/><bind command=\"up\" context=\"global\" "
        "keys=\"Ctrl+E\"/>",
        "<bind command=\"down\" context=\"reading\" keys=\"z\"/><unbind command=\"down\" context=\"reading\"/>",
        "<unbind command=\"read\" context=\"global\"/><unbind command=\"commands\" context=\"global\"/>",
        "<bind command=\"bogus\" context=\"reading\" keys=\"z\"/>",
        "<bind command=\"down\" context=\"editor\" keys=\"z\"/>",
        "<bind command=\"down\" context=\"reading\" keys=\"\"/>",
        "<bind command=\"down\" context=\"reading\" keys=\"z\" strange=\"yes\"/>",
        "<bind command=\"down\" context=\"reading\" keys=\"z\" keys=\"x\"/>",
        "<unbind command=\"down\" context=\"reading\" keys=\"z\"/>",
        "<bind command=\"down\" context=\"reading\" keys=\"z\"><child/></bind>", "<wat/>", "arbitrary text"}) {
    rejects(fixtures, xml(children));
  }

  for (const auto text :
       {"<keymap version=\"2\" profile=\"standard\"/>", "<keymap version=\"1\"/>",
        "<keymap version=\"1\" profile=\"unknown\"/>", "<keymap version=\"1\" profile=\"standard\" extra=\"yes\"/>",
        "<keymap version=\"1\" version=\"1\" profile=\"standard\"/>",
        "<keymap version=\"1\" profile=\"standard\"/><other/>",
        "<!DOCTYPE keymap><keymap version=\"1\" profile=\"standard\"/>", "<keymap version=\"1\" profile=\"standard\">",
        ""}) {
    rejects(fixtures, text);
  }

  for (const auto timeout : {"99", "5001", "-1", "100x", "", " 100", "999999999999999999999"}) {
    rejects(fixtures, xml("", "standard", timeout));
  }

  for (const auto keys :
       {"j", "G", "Space", "Enter", "Up", "Shift+Left", "Ctrl+Left", "Tab", "Shift+Tab", "Ctrl+X, j", "F1, Enter"}) {
    rejects(fixtures, xml("<bind command=\"open\" context=\"global\" keys=\"" + std::string(keys) + "\"/>"));
  }

  rejects(fixtures, xml("<bind command=\"down\" context=\"reading\" keys=\"a,b,c,d,e\"/>"), ErrorCode::LIMIT_EXCEEDED);
  rejects(fixtures, xml("<bind command=\"down\" context=\"reading\" keys=\"a|b|c|d|e|f|h|i|j\"/>"),
          ErrorCode::LIMIT_EXCEEDED);
  rejects(fixtures, std::string(64 * 1024 + 1, ' '), ErrorCode::LIMIT_EXCEEDED);

  const auto path = fixtures.write(xml(""));

  std::filesystem::remove(path);

  try {
    const auto unused = ReaderKeymap::load(path);
    (void)unused;
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::IO_ERROR, "Missing keymap did not report I/O error");

    return;
  }

  throw std::runtime_error("Missing keymap was accepted");
}
} // namespace

int main() {
  try {
    Fixtures fixtures;

    standardProfile();
    bookmarks();
    delimitedView(fixtures);
    widthMode(fixtures);
    vimProfile();
    emacsProfile();
    pendingLifecycle(fixtures);
    nativeActions();
    owningValue();
    configuration(fixtures);
    invalidConfiguration(fixtures);
    std::cout << "Reader keymap tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Reader keymap tests failed: " << error.what() << '\n';

    return 1;
  }
}
