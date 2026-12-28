// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/keymap.hpp"
#include "reader/document.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <new>
#include <pugixml.hpp>
#include <set>
#include <system_error>

namespace reader {
namespace {
constexpr std::size_t MAX_FILE_BYTES = 64 * 1024;
constexpr std::size_t MAX_BINDINGS = 128;
constexpr std::size_t MAX_ALTERNATIVES = 8;
constexpr std::size_t MAX_STROKES = 4;
constexpr int MIN_TIMEOUT_MS = 100;
constexpr int MAX_TIMEOUT_MS = 5000;

[[noreturn]] void invalid(std::string message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Keymap: " + std::move(message));
}

[[noreturn]] void limit(std::string message) {
  throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Keymap: " + std::move(message));
}

bool whitespace(char ch) noexcept {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

std::string_view trim(std::string_view text) noexcept {
  while (!text.empty() && whitespace(text.front())) {
    text.remove_prefix(1);
  }

  while (!text.empty() && whitespace(text.back())) {
    text.remove_suffix(1);
  }

  return text;
}

char32_t upper(char32_t ch) noexcept {
  return ch >= U'a' && ch <= U'z' ? ch - U'a' + U'A' : ch;
}

bool punctuation(char32_t scalar) noexcept {
  return scalar >= U'!' && scalar <= U'~' && !(scalar >= U'a' && scalar <= U'z') &&
         !(scalar >= U'A' && scalar <= U'Z') && !(scalar >= U'0' && scalar <= U'9');
}

std::string_view canonical(std::string_view command) noexcept {
  return command == "read" ? "commands" : command;
}

bool validCommand(std::string_view command) noexcept {
  static constexpr std::array COMMANDS{"commands",
                                       "open",
                                       "recent",
                                       "contents",
                                       "bookmark-add",
                                       "bookmarks",
                                       "alignment",
                                       "width-mode",
                                       "images",
                                       "theme",
                                       "text-encoding",
                                       "delimited-view",
                                       "next-link",
                                       "previous-link",
                                       "follow",
                                       "back",
                                       "up",
                                       "down",
                                       "previous-page",
                                       "next-page",
                                       "beginning",
                                       "ending",
                                       "page-fit",
                                       "zoom-in",
                                       "zoom-out",
                                       "quit",
                                       "find",
                                       "find-next",
                                       "find-previous",
                                       "reload-keymap",
                                       "scroll-page",
                                       "library",
                                       "library-rescan",
                                       "library-cancel",
                                       "library-sort",
                                       "library-filter",
                                       "library-add",
                                       "library-next",
                                       "library-previous",
                                       "opds",
                                       "opds-local",
                                       "opds-connect",
                                       "opds-search",
                                       "opds-home",
                                       "opds-back",
                                       "opds-next",
                                       "opds-previous",
                                       "opds-cancel",
                                       "opds-retry",
                                       "opds-new",
                                       "opds-edit",
                                       "opds-save",
                                       "opds-remove",
                                       "opds-open",
                                       "book-details",
                                       "book-card-back",
                                       "book-card-open",
                                       "library-folders",
                                       "opds-close-editor"};

  return std::ranges::find(COMMANDS, canonical(command)) != COMMANDS.end();
}

bool repeatable(std::string_view command) noexcept {
  return command == "up" || command == "down" || command == "previous-page" || command == "next-page" ||
         command == "beginning" || command == "ending" || command == "zoom-in" || command == "zoom-out" ||
         command == "next-link" || command == "previous-link" || command == "scroll-page";
}

bool eligible(KeymapContext binding, KeymapContext focus) noexcept {
  return binding == KeymapContext::GLOBAL || binding == focus;
}

std::optional<KeymapContext> parseContext(std::string_view name) noexcept {
  if (name == "global") {
    return KeymapContext::GLOBAL;
  }

  if (name == "reading") {
    return KeymapContext::READING;
  }

  if (name == "list") {
    return KeymapContext::LIST;
  }

  return {};
}

std::optional<portals::KeyEvent> keyEvent(const portals::InputEvent &event) noexcept {
  if (const auto *key = std::get_if<portals::KeyEvent>(&event)) {
    return *key;
  }

  if (const auto *text = std::get_if<portals::TextInputEvent>(&event)) {
    return portals::KeyEvent{portals::InputKey::CHARACTER, text->scalar, text->modifiers};
  }

  return {};
}

void attributes(pugi::xml_node node, std::initializer_list<std::string_view> names) {
  std::set<std::string_view> seen;

  for (const auto attribute : node.attributes()) {
    const std::string_view name = attribute.name();

    if (std::ranges::find(names, name) == names.end() || !seen.insert(name).second) {
      invalid("unknown or duplicate attribute '" + std::string(name) + "'");
    }
  }
}

bool ignorable(pugi::xml_node node) noexcept {
  return node.type() == pugi::node_comment || (node.type() == pugi::node_pcdata && trim(node.value()).empty());
}
} // namespace

std::optional<KeymapProfile> parseKeymapProfile(std::string_view text) noexcept {
  if (text == "standard") {
    return KeymapProfile::STANDARD;
  }

  if (text == "vim") {
    return KeymapProfile::VIM;
  }

  if (text == "emacs") {
    return KeymapProfile::EMACS;
  }

  return {};
}

std::string_view keymapProfileName(KeymapProfile profile) noexcept {
  switch (profile) {
  case KeymapProfile::STANDARD:
    return "standard";
  case KeymapProfile::VIM:
    return "vim";
  case KeymapProfile::EMACS:
    return "emacs";
  }

  return {};
}

ReaderKeymap::Alternative::Alternative() : strokes(0) {
}

ReaderKeymap::Alternative::Alternative(Alternative &&other) : strokes(0) {
  strokes.swap(other.strokes);
  label.swap(other.label);
}

ReaderKeymap::Alternative &ReaderKeymap::Alternative::operator=(Alternative &&other) noexcept {
  strokes.swap(other.strokes);
  label.swap(other.label);

  return *this;
}

ReaderKeymap::Binding::Binding() : alternatives(0) {
}

ReaderKeymap::Binding::Binding(Binding &&other) : alternatives(0) {
  command.swap(other.command);
  std::swap(context, other.context);
  alternatives.swap(other.alternatives);
}

ReaderKeymap::Binding &ReaderKeymap::Binding::operator=(Binding &&other) noexcept {
  command.swap(other.command);
  std::swap(context, other.context);
  alternatives.swap(other.alternatives);

  return *this;
}

void ReaderKeymap::parseKeys(std::string_view keys, std::vector<Alternative> &result) {

  while (true) {
    if (result.size() == MAX_ALTERNATIVES) {
      limit("too many alternatives (maximum 8)");
    }

    const auto separator = keys.find('|');
    auto alternativeText = trim(keys.substr(0, separator));
    Alternative alternative;

    while (true) {
      if (alternative.strokes.size() == MAX_STROKES) {
        limit("too many sequence strokes (maximum 4)");
      }

      const auto comma = alternativeText.find(',');
      const auto text = trim(alternativeText.substr(0, comma));

      if (text.empty() || !std::ranges::all_of(text, [](unsigned char ch) {
            return ch >= 32 && ch < 127;
          })) {
        invalid("empty or non-ASCII stroke");
      }

      Stroke stroke;
      const bool literal = text.size() == 1 || text == "Space";
      auto source = std::string(text);
      char32_t scalar{};

      if (literal) {
        scalar = text == "Space" ? U' ' : static_cast<unsigned char>(text.front());
        source = "0";
      } else {
        // The SDK accepts named keys and alphanumerics. Preserve punctuation
        // identity after parsing the modifiers rather than duplicating its grammar.
        const auto plus = text.rfind('+');

        if (plus != std::string_view::npos && plus + 2 == text.size()) {
          const auto last = static_cast<unsigned char>(text.back());

          if (last >= 33 && last <= 126 && last != '+' && last != ',' && last != '|') {
            scalar = last;
            source.back() = '0';
          }
        }
      }

      auto parsed = portals::parseShortcut(source, {MAX_FILE_BYTES, 1, 1});

      if (!parsed) {
        if (parsed.error().cause == portals::ShortcutErrorKind::NO_MEMORY) {
          throw std::bad_alloc{};
        }

        invalid("unsupported stroke '" + std::string(text) + "'");
      }

      stroke.shortcut = std::move(*parsed);
      stroke.literal = literal;
      auto &chord = stroke.shortcut.alternatives.front();

      if (scalar) {
        chord.scalar = scalar;
      }

      const auto modifiers = chord.modifiers;
      const bool unmodified = modifiers == portals::InputModifiers{};
      const bool traversalTab =
        chord.key == portals::InputKey::TAB && !modifiers.control && !modifiers.alt && !modifiers.super;

      if (chord.key == portals::InputKey::F10 || traversalTab ||
          (unmodified && chord.key == portals::InputKey::ESCAPE) ||
          (chord.key == portals::InputKey::CHARACTER && modifiers.control &&
           (upper(chord.scalar) == U'H' || upper(chord.scalar) == U'I' || upper(chord.scalar) == U'M' ||
            chord.scalar == U'['))) {
        invalid("reserved or terminal-ambiguous stroke '" + std::string(text) + "'");
      }

      if (!alternative.label.empty()) {
        alternative.label += ' ';
      }

      alternative.label += text;
      alternative.strokes.push_back(std::move(stroke));

      if (comma == std::string_view::npos) {
        break;
      }

      alternativeText.remove_prefix(comma + 1);
    }

    result.push_back(std::move(alternative));

    if (separator == std::string_view::npos) {
      break;
    }

    keys.remove_prefix(separator + 1);
  }
}

bool ReaderKeymap::overlaps(const Stroke &first, const Stroke &second) noexcept {
  const auto &a = first.shortcut.alternatives.front();
  const auto &b = second.shortcut.alternatives.front();

  if (a.key != b.key) {
    return false;
  }

  if (first.literal && second.literal) {
    return a.scalar == b.scalar;
  }

  if (first.literal || second.literal) {
    const auto &modified = first.literal ? b : a;

    return !modified.modifiers.control && !modified.modifiers.alt && !modified.modifiers.super &&
           upper(a.scalar) == upper(b.scalar);
  }

  auto firstModifiers = a.modifiers;
  auto secondModifiers = b.modifiers;

  if (a.key == portals::InputKey::CHARACTER && punctuation(a.scalar) && punctuation(b.scalar)) {
    firstModifiers.shift = false;
    secondModifiers.shift = false;
  }

  return firstModifiers == secondModifiers && upper(a.scalar) == upper(b.scalar);
}

bool ReaderKeymap::matches(const Stroke &stroke, const portals::InputEvent &event) noexcept {
  if (!stroke.literal) {
    const auto &chord = stroke.shortcut.alternatives.front();
    auto key = keyEvent(event);

    if (key && chord.key == portals::InputKey::CHARACTER && punctuation(chord.scalar) && !chord.modifiers.shift &&
        key->scalar == chord.scalar && key->modifiers.shift) {
      // The scalar already represents '<' or '>'; native input may additionally
      // observe the Shift used to produce it, whereas VT supplies only the scalar.
      key->modifiers.shift = false;

      return portals::matchShortcut(stroke.shortcut, *key, {.repeat = true}).has_value();
    }

    return portals::matchShortcut(stroke.shortcut, event, {.repeat = true}).has_value();
  }

  const auto key = keyEvent(event);

  return key && key->key == portals::InputKey::CHARACTER && key->action != portals::KeyAction::RELEASE &&
         key->scalar == stroke.shortcut.alternatives.front().scalar && !key->modifiers.control && !key->modifiers.alt &&
         !key->modifiers.super;
}

void ReaderKeymap::set(std::string_view command, KeymapContext context, std::string_view keys) {
  command = canonical(command);
  std::erase_if(bindings_, [&](const auto &binding) {
    return binding.command == command && binding.context == context;
  });

  if (!keys.empty()) {
    std::vector<Alternative> alternatives;

    parseKeys(keys, alternatives);

    if (context == KeymapContext::GLOBAL) {
      for (const auto &alternative : alternatives) {
        for (const auto &stroke : alternative.strokes) {
          const auto &chord = stroke.shortcut.alternatives.front();
          const auto modifiers = chord.modifiers;
          const bool modifiedCharacter =
            chord.key == portals::InputKey::CHARACTER && (modifiers.control || modifiers.alt || modifiers.super);
          const bool functionKey = chord.key >= portals::InputKey::F1 && chord.key <= portals::InputKey::F12;
          const bool historicalNavigation = ((command == "zoom-in" && chord.key == portals::InputKey::UP) ||
                                             (command == "zoom-out" && chord.key == portals::InputKey::DOWN)) &&
                                            modifiers.control && !modifiers.shift && !modifiers.alt && !modifiers.super;
          const bool historicalBack = command == "back" && chord.key == portals::InputKey::LEFT && modifiers.alt &&
                                      !modifiers.shift && !modifiers.control && !modifiers.super;

          if (!modifiedCharacter && !functionKey && !historicalNavigation && !historicalBack) {
            invalid("global bindings cannot take printable or editor navigation strokes");
          }
        }
      }
    }

    Binding binding;

    binding.command = command;
    binding.context = context;
    binding.alternatives.swap(alternatives);
    bindings_.push_back(std::move(binding));
  }
}

ReaderKeymap::ReaderKeymap(KeymapProfile profile) : profile_(profile) {
  if (keymapProfileName(profile).empty()) {
    invalid("unknown profile");
  }

  using enum KeymapContext;
  set("library", GLOBAL, "F1");
  set("library-rescan", GLOBAL, "Alt+R");
  set("library-sort", GLOBAL, "Alt+S");
  set("library-filter", GLOBAL, "Alt+F");
  set("opds", GLOBAL, "Alt+O");
  set("book-details", GLOBAL, "Alt+I");
  set("library-add", GLOBAL, "Alt+A");
  set("library-next", GLOBAL, "Alt+N");
  set("library-previous", GLOBAL, "Alt+P");
  set("commands", GLOBAL, "F2");
  set("open", GLOBAL, profile == KeymapProfile::EMACS ? "Ctrl+X, Ctrl+F" : "Ctrl+O");
  set("recent", GLOBAL, "F9");
  set("contents", GLOBAL, "F4");
  set("bookmark-add", READING, "Ctrl+D");
  set("bookmarks", GLOBAL, "Alt+B");
  set("alignment", GLOBAL, "F5");
  set("width-mode", GLOBAL, "Shift+F5");
  set("images", GLOBAL, "F7");
  set("theme", GLOBAL, "F12");
  set("text-encoding", GLOBAL, "Alt+E");
  set("delimited-view", GLOBAL, "Shift+F4");
  set("page-fit", GLOBAL, "F8");
  set("zoom-in", GLOBAL, "Ctrl+Up");
  set("zoom-out", GLOBAL, "Ctrl+Down");
  set("back", GLOBAL, "Alt+Left");
  set("find-next", GLOBAL, "F3");
  set("find-previous", GLOBAL, "Shift+F3");
  set("next-link", GLOBAL, "F6");
  set("previous-link", GLOBAL, "Shift+F6");
  set("reload-keymap", GLOBAL, "F11");
  set("quit", GLOBAL, profile == KeymapProfile::EMACS ? "Ctrl+Q | Ctrl+X, Ctrl+C" : "Ctrl+Q | Ctrl+C");

  if (profile == KeymapProfile::STANDARD) {
    set("find", GLOBAL, "Ctrl+F");
  } else {
    set("find", READING, profile == KeymapProfile::VIM ? "/" : "Ctrl+S");
    set("find-previous", READING, profile == KeymapProfile::VIM ? "N" : "Ctrl+R");

    if (profile == KeymapProfile::VIM) {
      set("find-next", READING, "n");
    }
  }

  for (const auto context : {READING, LIST}) {
    set("up", context,
        profile == KeymapProfile::VIM     ? "Up | k"
        : profile == KeymapProfile::EMACS ? "Up | Ctrl+P"
                                          : "Up");
    set("down", context,
        profile == KeymapProfile::VIM     ? "Down | j"
        : profile == KeymapProfile::EMACS ? "Down | Ctrl+N"
                                          : "Down");
    set("previous-page", context,
        profile == KeymapProfile::VIM     ? "PageUp | Ctrl+B"
        : profile == KeymapProfile::EMACS ? "PageUp | Alt+V"
                                          : "PageUp");
    const auto next = profile == KeymapProfile::VIM     ? "PageDown | Ctrl+F"
                      : profile == KeymapProfile::EMACS ? "PageDown | Ctrl+V"
                                                        : "PageDown";
    set("next-page", context, next);
    set("beginning", context,
        profile == KeymapProfile::VIM     ? "Home | g, g"
        : profile == KeymapProfile::EMACS ? "Home | Alt+<"
                                          : "Home");
    set("ending", context,
        profile == KeymapProfile::VIM     ? "End | G"
        : profile == KeymapProfile::EMACS ? "End | Alt+>"
                                          : "End");
    set("follow", context, "Enter");
  }

  set("zoom-in", READING, "+ | =");
  set("zoom-out", READING, "-");
  set("scroll-page", READING, "Space");
  validate();
}

ReaderKeymap::ReaderKeymap(ReaderKeymap &&other) : bindings_(0), pending_(0) {
  *this = std::move(other);
}

ReaderKeymap &ReaderKeymap::operator=(const ReaderKeymap &other) {
  ReaderKeymap copy(other);

  *this = std::move(copy);

  return *this;
}

ReaderKeymap &ReaderKeymap::operator=(ReaderKeymap &&other) noexcept {
  std::swap(profile_, other.profile_);
  std::swap(timeout_, other.timeout_);
  bindings_.swap(other.bindings_);
  pending_.swap(other.pending_);
  std::swap(strokeIndex_, other.strokeIndex_);
  std::swap(pendingContext_, other.pendingContext_);
  std::swap(deadline_, other.deadline_);

  return *this;
}

void ReaderKeymap::validate() const {
  if (bindings_.size() > MAX_BINDINGS) {
    limit("too many effective bindings (maximum 128)");
  }

  for (std::size_t i = 0; i < bindings_.size(); ++i) {
    const auto &first = bindings_[i];

    for (std::size_t j = i; j < bindings_.size(); ++j) {
      const auto &second = bindings_[j];

      if (first.context != second.context && first.context != KeymapContext::GLOBAL &&
          second.context != KeymapContext::GLOBAL) {
        continue;
      }

      for (std::size_t a = 0; a < first.alternatives.size(); ++a) {
        for (std::size_t b = i == j ? a + 1 : 0; b < second.alternatives.size(); ++b) {
          const auto &left = first.alternatives[a].strokes;
          const auto &right = second.alternatives[b].strokes;
          bool prefix = true;

          for (std::size_t k = 0; k < std::min(left.size(), right.size()); ++k) {
            if (!overlaps(left[k], right[k])) {
              prefix = false;
              break;
            }
          }

          if (prefix) {
            invalid("conflicting or ambiguous prefix for '" + first.command + "' and '" + second.command + "'");
          }
        }
      }
    }
  }
}

ReaderKeymap ReaderKeymap::load(const std::filesystem::path &path) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);

  if (error) {
    throw ReaderError(ErrorCode::IO_ERROR, "Keymap: cannot inspect configuration file");
  }

  if (size > MAX_FILE_BYTES) {
    limit("file exceeds 64 KiB");
  }

  std::ifstream input(path, std::ios::binary);
  std::string data(static_cast<std::size_t>(size), '\0');

  if (!input || !input.read(data.data(), static_cast<std::streamsize>(data.size())) ||
      input.peek() != std::char_traits<char>::eof() || input.bad()) {
    throw ReaderError(ErrorCode::IO_ERROR, "Keymap: cannot read configuration file or file changed while reading");
  }

  pugi::xml_document xml;
  const auto parsed = xml.load_buffer(
    data.data(), data.size(), pugi::parse_full | pugi::parse_fragment | pugi::parse_ws_pcdata, pugi::encoding_utf8);

  if (parsed.status == pugi::status_out_of_memory) {
    throw std::bad_alloc{};
  }

  if (!parsed) {
    invalid("malformed XML");
  }

  pugi::xml_node root;
  bool declaration{};

  for (const auto node : xml.children()) {
    if (ignorable(node)) {
      continue;
    }

    if (node.type() == pugi::node_declaration && !root && !declaration) {
      declaration = true;

      continue;
    }

    if (root || node.type() != pugi::node_element || std::string_view(node.name()) != "keymap") {
      invalid("expected one keymap root");
    }

    root = node;
  }

  attributes(root, {"version", "profile", "timeout-ms"});
  const auto profile = parseKeymapProfile(root.attribute("profile").value());

  if (!root || std::string_view(root.attribute("version").value()) != "1" || !profile) {
    invalid("expected version 1 and a known profile");
  }

  ReaderKeymap result(*profile);

  if (const auto attribute = root.attribute("timeout-ms")) {
    const std::string_view text = attribute.value();
    int timeout{};
    const auto number = std::from_chars(text.data(), text.data() + text.size(), timeout);

    if (number.ec != std::errc{} || number.ptr != text.data() + text.size() || timeout < MIN_TIMEOUT_MS ||
        timeout > MAX_TIMEOUT_MS) {
      invalid("timeout-ms must be an integer from 100 to 5000");
    }

    result.timeout_ = std::chrono::milliseconds(timeout);
  }

  std::set<std::pair<std::string, KeymapContext>> overrides;

  for (const auto node : root.children()) {
    if (ignorable(node)) {
      continue;
    }

    const std::string_view name = node.name();

    if (node.type() != pugi::node_element || (name != "bind" && name != "unbind")) {
      invalid("unknown child element");
    }

    if (name == "bind") {
      attributes(node, {"command", "context", "keys"});
    } else {
      attributes(node, {"command", "context"});
    }

    for (const auto child : node.children()) {
      if (!ignorable(child)) {
        invalid("bindings cannot contain child elements or text");
      }
    }

    const auto command = canonical(node.attribute("command").value());
    const auto context = parseContext(node.attribute("context").value());

    if (!validCommand(command) || !context || (name == "bind" && trim(node.attribute("keys").value()).empty())) {
      invalid("binding requires a known command, context and nonempty keys");
    }

    if (!overrides.emplace(command, *context).second) {
      invalid("duplicate override for '" + std::string(command) + "'");
    }

    if (overrides.size() > MAX_BINDINGS) {
      limit("too many overrides (maximum 128)");
    }

    result.set(command, *context, name == "bind" ? node.attribute("keys").value() : "");
  }

  result.validate();

  return result;
}

KeymapProfile ReaderKeymap::profile() const noexcept {
  return profile_;
}

std::string ReaderKeymap::label(std::string_view command, KeymapContext context) const {
  command = canonical(command);
  std::string result = command == "quit" ? "F10" : "";

  for (const auto &binding : bindings_) {
    if (binding.command != command || !eligible(binding.context, context)) {
      continue;
    }

    for (const auto &alternative : binding.alternatives) {
      if (!result.empty()) {
        result += " / ";
      }

      result += alternative.label;
    }
  }

  return result;
}

void ReaderKeymap::reset() noexcept {
  pending_.clear();
  strokeIndex_ = 0;
}

KeymapMatch ReaderKeymap::feed(const portals::InputEvent &event, KeymapContext context,
                               std::chrono::steady_clock::time_point now) {
  if (!pending_.empty() && (context != pendingContext_ || now >= deadline_)) {
    reset();
  }

  const auto key = keyEvent(event);

  if (!key) {
    reset();

    return {};
  }

  if (key->action == portals::KeyAction::RELEASE) {
    return {};
  }

  if (key->key == portals::InputKey::F10 && key->modifiers == portals::InputModifiers{}) {
    reset();

    return {true, key->action == portals::KeyAction::PRESS ? "quit" : ""};
  }

  if (key->key == portals::InputKey::ESCAPE && key->modifiers == portals::InputModifiers{} && !pending_.empty()) {
    reset();

    return {true, {}};
  }

  if (!pending_.empty()) {
    if (key->action == portals::KeyAction::REPEAT) {
      return {true, {}};
    }

    // Keep only alternatives that matched the complete prefix. No iterator or
    // event payload survives this call; a mismatch is deliberately consumed.
    std::erase_if(pending_, [&](const auto &index) {
      return !matches(bindings_[index.first].alternatives[index.second].strokes[strokeIndex_], event);
    });
    ++strokeIndex_;

    for (const auto &index : pending_) {
      const auto &binding = bindings_[index.first];

      if (binding.alternatives[index.second].strokes.size() == strokeIndex_) {
        reset();

        return {true, binding.command};
      }
    }

    deadline_ = now + timeout_;

    return {true, {}};
  }

  std::vector<std::pair<std::size_t, std::size_t>> candidates;

  for (std::size_t i = 0; i < bindings_.size(); ++i) {
    const auto &binding = bindings_[i];

    if (!eligible(binding.context, context)) {
      continue;
    }

    for (std::size_t j = 0; j < binding.alternatives.size(); ++j) {
      const auto &alternative = binding.alternatives[j];

      if (!matches(alternative.strokes.front(), event)) {
        continue;
      }

      if (alternative.strokes.size() == 1) {
        return {true, key->action == portals::KeyAction::REPEAT && !repeatable(binding.command) ? "" : binding.command};
      }

      if (key->action == portals::KeyAction::PRESS) {
        candidates.emplace_back(i, j);
      }
    }
  }

  if (!candidates.empty()) {
    pending_.swap(candidates);
    strokeIndex_ = 1;
    pendingContext_ = context;
    deadline_ = now + timeout_;

    return {true, {}};
  }

  return {};
}
} // namespace reader
