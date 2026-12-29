// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "reader/bookmarks.hpp"
#include "position_codec.hpp"
#include "state_file.hpp"
#include "state_lease.hpp"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <limits>
#include <pugixml.hpp>
#include <sstream>
#include <unordered_set>

namespace reader {
namespace {
constexpr std::size_t MAX_PATH_BYTES = 32 * 1024;
constexpr const char *STATE_NAME = "bookmarks.xml";

[[noreturn]] void invalid(const char *message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, message);
}

[[noreturn]] void ioError(const char *message) {
  throw ReaderError(ErrorCode::IO_ERROR, message);
}

[[noreturn]] void limitError(const char *message) {
  throw ReaderError(ErrorCode::LIMIT_EXCEEDED, message);
}

template <typename T> bool number(const char *text, T &value) {
  if (!text || !*text) {
    return false;
  }

  const auto end = text + std::char_traits<char>::length(text);
  const auto result = std::from_chars(text, end, value);

  return result.ec == std::errc{} && result.ptr == end;
}

// Validate Unicode scalars and XML 1.0 text before pugixml can escape/normalize it.
bool validText(std::string_view text, std::size_t limit, bool allowEmpty) {
  if ((!allowEmpty && text.empty()) || text.size() > limit) {
    return false;
  }

  for (std::size_t index = 0; index < text.size();) {
    const auto first = static_cast<unsigned char>(text[index++]);
    std::uint32_t scalar = first;
    std::uint32_t minimum{};
    unsigned rest{};

    if (first >= 0xc2 && first <= 0xdf) {
      scalar = first & 0x1f;
      minimum = 0x80;
      rest = 1;
    } else if (first >= 0xe0 && first <= 0xef) {
      scalar = first & 0xf;
      minimum = 0x800;
      rest = 2;
    } else if (first >= 0xf0 && first <= 0xf4) {
      scalar = first & 7;
      minimum = 0x10000;
      rest = 3;
    } else if (first >= 0x80) {
      return false;
    }

    if (rest > text.size() - index) {
      return false;
    }

    for (unsigned part = 0; part < rest; ++part) {
      const auto next = static_cast<unsigned char>(text[index++]);

      if ((next & 0xc0) != 0x80) {
        return false;
      }

      scalar = (scalar << 6) | (next & 0x3f);
    }

    const bool xmlWhitespace = scalar == 9 || scalar == 10 || scalar == 13;

    if (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff) ||
        (scalar < 0x20 && !xmlWhitespace) || (scalar >= 0x7f && scalar <= 0x9f) || scalar == 0xfffe ||
        scalar == 0xffff) {
      return false;
    }
  }

  return true;
}

void validateTitle(std::string_view title, const BookmarkLimits &limits) {
  if (!validText(title, limits.maxTitleBytes, false) || title.find_first_not_of(" \t\r\n") == std::string_view::npos) {
    invalid("Bookmark title must be nonblank bounded UTF-8 XML text");
  }
}

void validateMark(const Bookmark &mark, const BookmarkLimits &limits) {
  validateTitle(mark.title, limits);

  if (!validText(mark.excerpt, limits.maxExcerptBytes, true) || !validText(mark.position.pageId, 4096, true) ||
      !detail::validReadingPosition(mark.position)) {
    invalid("Invalid bookmark excerpt or reading position");
  }

  const auto &context = mark.presentation;
  const bool table = context.view == BookmarkView::TABLE;

  if ((context.view != BookmarkView::READING && context.view != BookmarkView::SOURCE && !table) ||
      (context.encoding < TextEncoding::AUTO || context.encoding > TextEncoding::ISO_2022_JP) ||
      (context.textMode != TextMode::AUTO && context.textMode != TextMode::LITERAL &&
       context.textMode != TextMode::REFLOW) ||
      table != context.table.has_value()) {
    invalid("Invalid bookmark representation or decoding context");
  }

  if (table && (!mark.position.pageId.empty() || mark.position.textByteOffset || mark.position.sourceByteOffset ||
                mark.position.generatedImageFraction || mark.position.comicFingerprint != 0)) {
    invalid("Invalid table bookmark coordinates");
  }

  if (context.view == BookmarkView::SOURCE &&
      (!mark.position.pageId.empty() || mark.position.generatedImageFraction || mark.position.comicFingerprint != 0)) {
    invalid("A fixed-page or generated-image mark cannot be restored in source view");
  }
}

std::string utf8(const std::filesystem::path &path) {
  const auto value = path.generic_u8string();

  return {value.begin(), value.end()};
}

std::string driveSpelling(std::string text) {
#ifdef _WIN32
  // DOS drive letters are case-insensitive; preserve every directory and filename component.
  if (text.size() >= 2 && text[1] == ':' && text[0] >= 'a' && text[0] <= 'z') {
    text[0] = static_cast<char>(text[0] - 'a' + 'A');
  }
#endif

  return text;
}

bool validCatalogue(std::string_view id) {
  return id.size() == 32 && std::ranges::all_of(id, [](char byte) {
           return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f');
         });
}

std::string managedKey(const BookmarkManagedIdentity &managed) {
  if (!validCatalogue(managed.catalogueId) || managed.publicationId == 0) {
    invalid("Invalid bookmark managed publication identity");
  }

  return "library:" + managed.catalogueId + ":" + std::to_string(managed.publicationId);
}

bool validKey(std::string_view key) {
  if (key.starts_with("path:")) {
    const auto text = key.substr(5);

    if (!validText(text, MAX_PATH_BYTES, false)) {
      return false;
    }

    const auto bytes = std::u8string_view(reinterpret_cast<const char8_t *>(text.data()), text.size());
    const auto path = std::filesystem::path(bytes);

    return path.is_absolute() && path.lexically_normal() == path;
  }

  if (!key.starts_with("library:") || key.size() <= 41 || key[40] != ':' || !validCatalogue(key.substr(8, 32))) {
    return false;
  }

  std::uint64_t id{};
  const auto digits = key.substr(41);
  const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), id);

  return result.ec == std::errc{} && result.ptr == digits.data() + digits.size() && id != 0 &&
         digits == std::to_string(id);
}

bool sameLeafSpelling(std::string_view opened, std::string_view canonical) {
  const auto openedBytes = std::u8string_view(reinterpret_cast<const char8_t *>(opened.data()), opened.size());
  const auto canonicalBytes = std::u8string_view(reinterpret_cast<const char8_t *>(canonical.data()), canonical.size());

  return std::filesystem::path(openedBytes).filename() == std::filesystem::path(canonicalBytes).filename();
}

struct Source {
  std::filesystem::path canonical;
  std::string path;
  std::string openedPath;
  std::uintmax_t size{};
  std::int64_t modified{};
};

Source sourceFor(const BookmarkBook &book) {
  std::error_code error;
  Source source;

  source.canonical = std::filesystem::canonical(book.path, error);

  if (error) {
    ioError("Cannot resolve bookmark source");
  }

  const bool directory = std::filesystem::is_directory(source.canonical, error);

  if (error) {
    ioError("Cannot inspect bookmark source kind");
  }

  source.size = directory ? 0 : std::filesystem::file_size(source.canonical, error);

  if (error) {
    ioError("Cannot inspect bookmark source size");
  }

  const auto modified = std::filesystem::last_write_time(source.canonical, error);

  if (error) {
    ioError("Cannot inspect bookmark source modification time");
  }

  source.modified = modified.time_since_epoch().count();
  source.path = utf8(source.canonical);

  if (!validText(source.path, MAX_PATH_BYTES, false)) {
    invalid("Invalid or oversized bookmark source path");
  }

  if (source.size != book.expectedSize || source.modified != book.expectedModified) {
    ioError("Bookmark source changed since it was opened; saved bookmarks were preserved");
  }

  // Optional provenance must not narrow the existing relative/non-normal source-path contract.
  auto opened = std::filesystem::absolute(book.path, error);

  if (!error) {
    opened = opened.lexically_normal();
    const auto text = utf8(opened);

    // Lexical removal of symlink/.. components is safe only when this still names the loaded file.
    if (validKey("path:" + text) && std::filesystem::equivalent(opened, source.canonical, error) && !error) {
      const auto spelling = driveSpelling(text);

      if (spelling != source.path && sameLeafSpelling(spelling, source.path)) {
        source.openedPath = spelling;
      }
    }
  }

  return source;
}

struct BookRecord {
  std::string key;
  std::uintmax_t size{};
  std::int64_t modified{};
  // Optional opened_path proves only parent aliases with unchanged exact leaf spelling.
  // It is unmanaged provenance, never an unmanaged lookup or managed routing key.
  // Older version-one records omit it; older readers reject this optional field without rewriting.
  std::string openedPath;
  std::vector<std::string> aliases;
  std::vector<Bookmark> marks;
};

struct State {
  BookmarkId nextId{1};
  std::vector<BookRecord> books;
};

void attribute(pugi::xml_node node, const char *name, const std::string &value) {
  auto item = node.append_attribute(name);

  if (!item || !item.set_value(value.c_str())) {
    ioError("Cannot allocate bookmark XML attribute");
  }
}

pugi::xml_node child(pugi::xml_node node, const char *name) {
  auto item = node.append_child(name);

  if (!item) {
    ioError("Cannot allocate bookmark XML node");
  }

  return item;
}

void textChild(pugi::xml_node node, const char *name, const std::string &text) {
  auto item = child(node, name);

  if (!item.text().set(text.c_str())) {
    ioError("Cannot allocate bookmark XML text");
  }
}

void writeMark(pugi::xml_node node, const BookRecord &book, const Bookmark &mark) {
  attribute(node, "id", std::to_string(mark.id));
  attribute(node, "view", std::to_string(static_cast<int>(mark.presentation.view)));
  attribute(node, "encoding", std::to_string(static_cast<int>(mark.presentation.encoding)));
  attribute(node, "text_mode", std::to_string(static_cast<int>(mark.presentation.textMode)));
  textChild(node, "title", mark.title);
  textChild(node, "excerpt", mark.excerpt);

  if (mark.presentation.table) {
    attribute(node, "record", std::to_string(mark.presentation.table->record));
    attribute(node, "column", std::to_string(mark.presentation.table->column));
  }

  const detail::PositionSource source{book.key, book.size, book.modified};

  detail::writePositionNode(child(node, "position"), &source, mark.position);
}

std::string markSignature(const BookRecord &book) {
  pugi::xml_document xml;
  auto root = child(xml, "marks");

  for (const auto &mark : book.marks) {
    writeMark(child(root, "mark"), book, mark);
  }

  // Imported aliases can have different path keys; compare all actual mark values and IDs.
  for (auto mark : root.children("mark")) {
    mark.child("position").remove_attribute("source");
  }

  std::ostringstream output;

  output.exceptions(std::ios::badbit | std::ios::failbit);
  xml.save(output, "", pugi::format_raw, pugi::encoding_utf8);

  return output.str();
}

std::string encode(const State &state, const BookmarkLimits &limits) {
  pugi::xml_document xml;
  auto root = child(xml, "bookmarks");

  attribute(root, "version", "1");
  attribute(root, "next_id", std::to_string(state.nextId));

  for (const auto &book : state.books) {
    auto node = child(root, "book");

    attribute(node, "key", book.key);
    attribute(node, "size", std::to_string(book.size));
    attribute(node, "mtime", std::to_string(book.modified));

    if (!book.openedPath.empty()) {
      attribute(node, "opened_path", book.openedPath);
    }

    for (const auto &alias : book.aliases) {
      textChild(node, "alias", alias);
    }

    for (const auto &mark : book.marks) {
      writeMark(child(node, "mark"), book, mark);
    }
  }

  class BoundedWriter final : public pugi::xml_writer {
  public:
    explicit BoundedWriter(std::size_t limit) : limit_(limit) {
    }

    void write(const void *data, std::size_t size) override {
      if (size > limit_ - bytes.size()) {
        limitError("Bookmark state exceeds its byte limit");
      }

      bytes.append(static_cast<const char *>(data), size);
    }

    std::string bytes;

  private:
    std::size_t limit_;
  };

  BoundedWriter writer(limits.maxStateBytes);

  xml.save(writer, "", pugi::format_raw, pugi::encoding_utf8);

  auto data = std::move(writer.bytes);

  return data;
}

std::string nodeText(pugi::xml_node node) {
  if (!node || node.first_child() != node.last_child() ||
      (node.first_child() && node.first_child().type() != pugi::node_pcdata &&
       node.first_child().type() != pugi::node_cdata)) {
    invalid("Malformed bookmark text field");
  }

  return node.text().get();
}

void validateAttributes(pugi::xml_node node, std::initializer_list<std::string_view> names) {
  std::unordered_set<std::string_view> seen;

  for (auto item : node.attributes()) {
    const std::string_view name = item.name();

    if (std::ranges::find(names, name) == names.end() || !seen.insert(name).second) {
      invalid("Unknown or duplicate bookmark XML attribute; existing state was preserved");
    }
  }
}

void validateMarkChildren(pugi::xml_node node) {
  for (auto item : node.children()) {
    if (item.type() == pugi::node_pcdata &&
        std::string_view(item.value()).find_first_not_of(" \t\r\n") == std::string_view::npos) {
      continue;
    }

    const std::string_view name = item.name();

    if (name != "title" && name != "excerpt" && name != "position") {
      invalid("Unknown bookmark XML child; existing state was preserved");
    }

    if (name == "position") {
      if (item.first_child()) {
        invalid("Malformed logical bookmark position element");
      }

      validateAttributes(item, {"version",     "block_layout", "position_kind", "generated_image_fraction",
                                "source_byte", "text_byte",    "source",        "size",
                                "mtime",       "block",        "fraction",      "alignment",
                                "columns",     "images",       "page",          "fit",
                                "zoom",        "pan_x",        "pan_y",         "manifest"});

      const std::string_view version = item.attribute("version").value();
      const std::string_view kind = item.attribute("position_kind").value();
      const bool versionSix = version == "6";

      // PositionStore deliberately ignores some legacy fields. Bookmark mutations must
      // reject those combinations instead of silently dropping data during a rewrite.
      if ((version != "2" && version != "3" && version != "4" && version != "5" && !versionSix) ||
          static_cast<bool>(item.attribute("block_layout")) != versionSix ||
          static_cast<bool>(item.attribute("position_kind")) != versionSix ||
          static_cast<bool>(item.attribute("text_byte")) != (version == "3" || (versionSix && kind == "text")) ||
          static_cast<bool>(item.attribute("source_byte")) != (version == "4" || (versionSix && kind == "source")) ||
          static_cast<bool>(item.attribute("generated_image_fraction")) !=
            (version == "5" || (versionSix && kind == "generated"))) {
        invalid("Conflicting logical bookmark version and coordinate fields; existing state was preserved");
      }

      for (const auto *required : {"version", "source", "size", "mtime", "block", "fraction", "alignment", "columns",
                                   "images", "page", "fit", "zoom", "pan_x", "pan_y", "manifest"}) {
        if (!item.attribute(required)) {
          invalid("Missing logical bookmark position field; existing state was preserved");
        }
      }

    } else {
      validateAttributes(item, {});
    }
  }
}

State readState(const std::filesystem::path &path, const BookmarkLimits &limits) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);

  if (error == std::errc::no_such_file_or_directory) {
    return {};
  }

  if (error) {
    ioError("Cannot inspect bookmark state");
  }

  if (size > limits.maxStateBytes) {
    limitError("Bookmark state exceeds its byte limit; existing state was preserved");
  }

  std::ifstream input(path, std::ios::binary);

  if (!input) {
    ioError("Cannot open bookmark state");
  }

  std::string data(static_cast<std::size_t>(size), '\0');

  input.read(data.data(), static_cast<std::streamsize>(data.size()));

  if (input.bad() || input.gcount() != static_cast<std::streamsize>(size)) {
    ioError("Cannot completely read bookmark state");
  }

  pugi::xml_document xml;
  const auto parsed = xml.load_buffer(data.data(), data.size(), pugi::parse_default | pugi::parse_ws_pcdata);
  auto root = xml.child("bookmarks");
  State state;

  if (!parsed || !root || xml.first_child() != root || root.next_sibling() ||
      std::string_view(root.attribute("version").value()) != "1" ||
      !number(root.attribute("next_id").value(), state.nextId) || state.nextId == 0) {
    invalid("Malformed or unsupported bookmark state; existing state was preserved");
  }

  validateAttributes(root, {"version", "next_id"});

  std::unordered_set<std::string> keys;
  std::unordered_set<BookmarkId> ids;
  std::size_t total{};

  for (auto node : root.children()) {
    if (node.type() == pugi::node_pcdata &&
        std::string_view(node.value()).find_first_not_of(" \t\r\n") == std::string_view::npos) {
      continue;
    }

    if (std::string_view(node.name()) != "book" || state.books.size() >= limits.maxBooks) {
      invalid("Malformed or oversized bookmark book collection");
    }

    validateAttributes(node, {"key", "size", "mtime", "opened_path"});

    BookRecord book;

    book.key = node.attribute("key").value();

    if (!validKey(book.key) || !keys.insert(book.key).second || !number(node.attribute("size").value(), book.size) ||
        !number(node.attribute("mtime").value(), book.modified)) {
      invalid("Malformed or conflicting bookmark book identity");
    }

    if (const auto opened = node.attribute("opened_path")) {
      book.openedPath = opened.value();

      if (!book.key.starts_with("path:") || !validKey("path:" + book.openedPath) ||
          !sameLeafSpelling(book.openedPath, std::string_view(book.key).substr(5))) {
        invalid("Malformed unmanaged bookmark opened-path provenance");
      }
    }

    std::unordered_set<std::string> aliases;
    const detail::PositionSource source{book.key, book.size, book.modified};

    for (auto item : node.children()) {
      const std::string_view name = item.name();

      if (item.type() == pugi::node_pcdata &&
          std::string_view(item.value()).find_first_not_of(" \t\r\n") == std::string_view::npos) {
        continue;
      }

      if (name == "alias") {
        validateAttributes(item, {});

        auto alias = nodeText(item);

        if (!book.key.starts_with("library:") || book.aliases.size() >= limits.maxAliases ||
            !validKey("path:" + alias) || !aliases.insert(alias).second) {
          invalid("Malformed bookmark path alias");
        }

        book.aliases.push_back(std::move(alias));

        continue;
      }

      if (name != "mark" || book.marks.size() >= limits.maxBookmarks || total >= limits.maxTotalBookmarks) {
        invalid("Malformed or oversized bookmark collection");
      }

      validateAttributes(item, {"id", "view", "encoding", "text_mode", "record", "column"});
      validateMarkChildren(item);

      Bookmark mark;
      int view{}, mode{}, codec{};

      if (!number(item.attribute("id").value(), mark.id) || mark.id == 0 || mark.id >= state.nextId ||
          !ids.insert(mark.id).second || !number(item.attribute("view").value(), view) ||
          !number(item.attribute("text_mode").value(), mode) || !number(item.attribute("encoding").value(), codec) ||
          item.child("title").next_sibling("title") || item.child("excerpt").next_sibling("excerpt") ||
          item.child("position").next_sibling("position")) {
        invalid("Malformed or conflicting bookmark identifier or context");
      }

      mark.title = nodeText(item.child("title"));
      mark.excerpt = nodeText(item.child("excerpt"));
      mark.presentation.view = static_cast<BookmarkView>(view);
      mark.presentation.textMode = static_cast<TextMode>(mode);
      mark.presentation.encoding = static_cast<TextEncoding>(codec);

      if (item.attribute("record") || item.attribute("column")) {
        TableBookmarkPosition table;

        if (!number(item.attribute("record").value(), table.record) ||
            !number(item.attribute("column").value(), table.column)) {
          invalid("Malformed table bookmark coordinates");
        }

        mark.presentation.table = table;
      }

      const auto position = detail::readPositionNode(item.child("position"), &source);

      if (!position) {
        invalid("Malformed or stale logical bookmark position");
      }

      mark.position = *position;
      validateMark(mark, limits);
      book.marks.push_back(std::move(mark));
      ++total;
    }

    state.books.push_back(std::move(book));
  }

  return state;
}

bool ownedOrMissing(const std::filesystem::path &path, const Source &source) {
  std::error_code error;
  const bool exists = std::filesystem::exists(path, error);

  if (error) {
    ioError("Cannot inspect previous bookmark source path");
  }

  if (!exists) {
    return true;
  }

  const bool same = std::filesystem::equivalent(path, source.canonical, error);

  if (error) {
    ioError("Cannot verify previous bookmark source ownership");
  }

  return same;
}

// Aliases are provenance, never authority for routing an unmanaged path to a publication.
// Only caller-supplied catalogue/publication identity selects a managed record.
std::vector<std::string> importPaths(const BookmarkBook &book, const Source &source, const BookmarkLimits &limits) {
  if (book.legacyPaths.size() > limits.maxAliases) {
    limitError("Too many explicit bookmark path aliases");
  }

  std::vector<std::string> paths{source.path};

  for (const auto &path : book.legacyPaths) {
    auto text = utf8(path);

    if (!validKey("path:" + text)) {
      invalid("Bookmark legacy paths must be bounded absolute normalized paths");
    }

    text = driveSpelling(std::move(text));

    if (!ownedOrMissing(path, source)) {
      continue;
    }

    if (std::ranges::find(paths, text) == paths.end()) {
      paths.push_back(text);
    }
  }

  if (paths.size() > limits.maxAliases) {
    limitError("Too many bookmark path aliases including the current source");
  }

  return paths;
}

struct Resolution {
  std::size_t index{};
  bool exists{};
  bool migrated{};
};

void checkVersion(const BookRecord &record, const Source &source) {
  if (record.size != source.size || record.modified != source.modified) {
    ioError("Saved bookmarks belong to a different source version; existing state was preserved");
  }
}

bool unchangedOpenedParent(const BookRecord &record) {
  const auto opened =
    std::u8string_view(reinterpret_cast<const char8_t *>(record.openedPath.data()), record.openedPath.size());
  const auto canonical =
    std::u8string_view(reinterpret_cast<const char8_t *>(record.key.data() + 5), record.key.size() - 5);
  const auto openedParent = std::filesystem::path(opened).parent_path();
  const auto canonicalParent = std::filesystem::path(canonical).parent_path();
  std::error_code error;

  for (const auto &parent : {openedParent, canonicalParent}) {
    const bool exists = std::filesystem::exists(parent, error);

    if (error) {
      ioError("Cannot inspect saved bookmark opened-path parent");
    }

    if (!exists) {
      return false;
    }
  }

  const bool same = std::filesystem::equivalent(openedParent, canonicalParent, error);

  if (error) {
    ioError("Cannot verify saved bookmark opened-path parent binding");
  }

  return same;
}

// Examine bounded saved records only. A recorded spelling is usable solely through an explicit,
// currently eligible caller alias; never resolve its now-missing parent to discover another record.
std::vector<std::size_t> importCandidates(const State &state, const BookmarkBook &book, const Source &source,
                                          const std::vector<std::string> &paths) {
  std::vector<std::size_t> candidates;

  for (std::size_t index = 0; index < state.books.size(); ++index) {
    const auto &record = state.books[index];

    if (!record.key.starts_with("path:")) {
      continue;
    }

    const auto canonical = record.key.substr(5);
    const bool exact = std::ranges::find(paths, canonical) != paths.end();
    const bool proven =
      !record.openedPath.empty() && sameLeafSpelling(record.openedPath, canonical) &&
      std::ranges::any_of(book.legacyPaths, [&](const auto &path) {
        const auto spelling = driveSpelling(utf8(path));

        return spelling == driveSpelling(record.openedPath) && std::ranges::find(paths, spelling) != paths.end();
      });

    if (!exact && (!proven || !unchangedOpenedParent(record))) {
      continue;
    }

    const auto bytes = std::u8string_view(reinterpret_cast<const char8_t *>(canonical.data()), canonical.size());

    // Both key matches and provenance matches must respect the original canonical source owner.
    if (!ownedOrMissing(std::filesystem::path(bytes), source)) {
      continue;
    }

    checkVersion(record, source);
    candidates.push_back(index); // One visit per record also deduplicates canonical/provenance matches.
  }

  return candidates;
}

Resolution resolve(State &state, const BookmarkBook &book, const Source &source, const BookmarkLimits &limits) {
  const auto key = book.managed ? managedKey(*book.managed) : "path:" + source.path;
  const auto existing = std::ranges::find(state.books, key, &BookRecord::key);

  if (existing != state.books.end()) {
    checkVersion(*existing, source);

    if (book.managed) {
      const auto paths = importPaths(book, source, limits);

      for (const auto index : importCandidates(state, book, source, paths)) {
        if (!state.books[index].marks.empty()) {
          invalid("Managed and explicit path bookmark states conflict; both records were preserved");
        }
      }
    }

    return {static_cast<std::size_t>(existing - state.books.begin()), true, false};
  }

  if (!book.managed) {
    if (!book.legacyPaths.empty()) {
      invalid("Unregistered bookmark sources cannot import previous path aliases");
    }

    return {state.books.size(), false, false};
  }

  const auto paths = importPaths(book, source, limits);
  auto candidates = importCandidates(state, book, source, paths);
  std::optional<std::string> signature;

  for (const auto index : candidates) {
    const auto candidate = markSignature(state.books[index]);

    if (signature && *signature != candidate) {
      invalid("Conflicting explicit legacy bookmark states; existing records were preserved");
    }

    signature = candidate;
  }

  if (candidates.empty()) {
    return {state.books.size(), false, false};
  }

  BookRecord managed = state.books[candidates.front()];

  managed.key = key;
  managed.openedPath.clear();
  managed.aliases = paths;
  std::ranges::sort(candidates, std::greater<>());

  for (const auto index : candidates) {
    state.books.erase(state.books.begin() + static_cast<std::ptrdiff_t>(index));
  }

  state.books.push_back(std::move(managed));

  return {state.books.size() - 1, true, true};
}

void ensureDirectory(const std::filesystem::path &directory) {
  std::error_code error;

  std::filesystem::create_directories(directory, error);

  if (error) {
    ioError("Cannot create bookmark state directory");
  }
}

void saveState(const std::filesystem::path &path, const State &state, const BookmarkLimits &limits,
               const BookmarkBook &book) {
  const auto data = encode(state, limits);

  // Recheck the caller's loaded version after all parsing, import and serialization work.
  (void)sourceFor(book);
  detail::atomicWrite(path, data,
                      {"Cannot create temporary bookmark state", "Cannot allocate temporary bookmark state",
                       "Cannot write or replace bookmark state"});
}

BookRecord &createRecord(State &state, const BookmarkBook &book, const Source &source, const BookmarkLimits &limits) {
  if (state.books.size() >= limits.maxBooks) {
    limitError("Bookmark book count limit reached");
  }

  BookRecord record;

  record.key = book.managed ? managedKey(*book.managed) : "path:" + source.path;
  record.openedPath = book.managed ? std::string{} : source.openedPath;
  record.size = source.size;
  record.modified = source.modified;

  if (book.managed) {
    record.aliases = importPaths(book, source, limits);
  }

  state.books.push_back(std::move(record));

  return state.books.back();
}

std::size_t totalMarks(const State &state) {
  std::size_t total{};

  for (const auto &book : state.books) {
    total += book.marks.size();
  }

  return total;
}
} // namespace

BookmarkStore::BookmarkStore(std::filesystem::path directory, BookmarkLimits limits)
    : directory_(directory.empty() ? PositionStore().directory().parent_path() / "bookmarks" : std::move(directory)),
      limits_(limits) {
  if (!limits_.maxBooks || !limits_.maxBookmarks || !limits_.maxTotalBookmarks || !limits_.maxTitleBytes ||
      !limits_.maxExcerptBytes || !limits_.maxStateBytes || !limits_.maxAliases ||
      limits_.maxStateBytes > std::numeric_limits<std::uint32_t>::max() ||
      limits_.maxStateBytes > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
    invalid("Bookmark limits must be positive and fit stream sizes");
  }
}

const std::filesystem::path &BookmarkStore::directory() const noexcept {
  return directory_;
}

std::vector<Bookmark> BookmarkStore::list(const BookmarkBook &book) const {
  const auto source = sourceFor(book);

  ensureDirectory(directory_);

  const auto path = directory_ / STATE_NAME;
  const detail::StateFileLease lease(path);
  auto state = readState(path, limits_);
  const auto resolution = resolve(state, book, source, limits_);

  if (resolution.migrated) {
    saveState(path, state, limits_, book);
  }

  return resolution.exists ? state.books[resolution.index].marks : std::vector<Bookmark>{};
}

BookmarkId BookmarkStore::add(const BookmarkBook &book, std::string title, std::string excerpt,
                              const ReadingPosition &position, const BookmarkPresentation &presentation) const {
  Bookmark mark;

  mark.title = std::move(title);
  mark.excerpt = std::move(excerpt);
  mark.position = position;
  mark.presentation = presentation;
  validateMark(mark, limits_);

  const auto source = sourceFor(book);

  ensureDirectory(directory_);

  const auto path = directory_ / STATE_NAME;
  const detail::StateFileLease lease(path);
  auto state = readState(path, limits_);
  const auto resolution = resolve(state, book, source, limits_);

  if (state.nextId == std::numeric_limits<BookmarkId>::max()) {
    limitError("Bookmark identifier space exhausted");
  }

  if (totalMarks(state) >= limits_.maxTotalBookmarks) {
    limitError("Total bookmark count limit reached");
  }

  auto &record = resolution.exists ? state.books[resolution.index] : createRecord(state, book, source, limits_);

  if (record.marks.size() >= limits_.maxBookmarks) {
    limitError("Per-book bookmark count limit reached");
  }

  mark.id = state.nextId++;

  const auto id = mark.id;

  record.marks.push_back(std::move(mark));
  saveState(path, state, limits_, book);

  return id;
}

bool BookmarkStore::rename(const BookmarkBook &book, BookmarkId id, std::string title) const {
  validateTitle(title, limits_);

  const auto source = sourceFor(book);

  ensureDirectory(directory_);

  const auto path = directory_ / STATE_NAME;
  const detail::StateFileLease lease(path);
  auto state = readState(path, limits_);
  const auto resolution = resolve(state, book, source, limits_);
  bool found{};

  if (resolution.exists) {
    auto &marks = state.books[resolution.index].marks;
    const auto mark = std::ranges::find(marks, id, &Bookmark::id);

    if (mark != marks.end()) {
      mark->title = std::move(title);
      found = true;
    }
  }

  if (found || resolution.migrated) {
    saveState(path, state, limits_, book);
  }

  return found;
}

bool BookmarkStore::erase(const BookmarkBook &book, BookmarkId id) const {
  const auto source = sourceFor(book);

  ensureDirectory(directory_);

  const auto path = directory_ / STATE_NAME;
  const detail::StateFileLease lease(path);
  auto state = readState(path, limits_);
  const auto resolution = resolve(state, book, source, limits_);
  bool found{};

  if (resolution.exists) {
    auto &marks = state.books[resolution.index].marks;
    const auto mark = std::ranges::find(marks, id, &Bookmark::id);

    if (mark != marks.end()) {
      marks.erase(mark);
      found = true;
    }
  }

  if (found || resolution.migrated) {
    saveState(path, state, limits_, book);
  }

  return found;
}
} // namespace reader
