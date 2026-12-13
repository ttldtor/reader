// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/book_metadata.hpp"
#include "reader/book_details.hpp"
#include "reader/document.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <exception>
#include <fstream>
#include <limits>
#include <map>
#include <miniz.h>
#include <new>
#include <optional>
#include <pugixml.hpp>
#include <sstream>
#include <string_view>
#include <utility>

namespace reader {
namespace {
constexpr std::size_t READ_CHUNK_BYTES = 4096;
constexpr std::size_t ZIP_END_BYTES = 22;
constexpr std::size_t ZIP_MAX_COMMENT_BYTES = 65535;
constexpr std::size_t MAX_DIAGNOSTIC_BYTES = 4096;

class MetadataFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void checkStop(std::stop_token stop) {
  if (stop.stop_requested()) {
    throw ReaderError(ErrorCode::IO_ERROR, "Metadata read cancelled");
  }
}

std::string lower(std::string text) {
  std::ranges::transform(text, text.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });

  return text;
}

std::string extension(const std::filesystem::path &path) {
  const auto utf8 = path.extension().u8string();

  return lower(std::string(reinterpret_cast<const char *>(utf8.data()), utf8.size()));
}

std::string extensionFormat(const std::filesystem::path &path) {
  const auto suffix = extension(path);
  constexpr std::pair<std::string_view, std::string_view> FORMATS[]{
    {".fb2", "FB2"},           {".zip", "ZIP"},   {".epub", "EPUB"}, {".docx", "DOCX"},   {".odt", "ODT"},
    {".pdf", "PDF"},           {".djvu", "DjVu"}, {".djv", "DjVu"},  {".cbz", "CBZ"},     {".cbr", "CBR"},
    {".cb7", "CB7"},           {".rar", "RAR"},   {".7z", "7z"},     {".chm", "CHM"},     {".doc", "DOC"},
    {".rtf", "RTF"},           {".html", "HTML"}, {".htm", "HTML"},  {".xhtml", "XHTML"}, {".md", "Markdown"},
    {".markdown", "Markdown"}, {".txt", "Text"},  {".text", "Text"}, {".mobi", "MOBI"},   {".azw", "MOBI"},
    {".azw3", "MOBI"}};

  for (const auto &[candidate, name] : FORMATS) {
    if (suffix == candidate) {
      return std::string(name);
    }
  }

  return "Unknown";
}

// Admit complete UTF-8 scalars only, remove controls, and collapse whitespace.
// XML parsers return UTF-8, while filenames may still contain invalid native bytes on POSIX.
std::string cleanText(std::string_view input, std::size_t cap) {
  std::string output;
  bool space{};

  for (std::size_t offset = 0; offset < input.size();) {
    const auto first = static_cast<unsigned char>(input[offset]);
    std::size_t length = first < 0x80                     ? 1
                         : first >= 0xc2 && first <= 0xdf ? 2
                         : first >= 0xe0 && first <= 0xef ? 3
                         : first >= 0xf0 && first <= 0xf4 ? 4
                                                          : 0;
    std::uint32_t scalar = length == 1 ? first : first & (0x7fU >> length);

    if (!length || length > input.size() - offset) {
      ++offset;
      continue;
    }

    bool valid = true;

    for (std::size_t index = 1; index < length; ++index) {
      const auto next = static_cast<unsigned char>(input[offset + index]);

      valid = valid && (next & 0xc0) == 0x80;
      scalar = (scalar << 6) | (next & 0x3f);
    }

    valid = valid && !(length == 2 && scalar < 0x80) && !(length == 3 && scalar < 0x800) &&
            !(length == 4 && scalar < 0x10000) && scalar <= 0x10ffff && !(scalar >= 0xd800 && scalar <= 0xdfff);

    if (!valid) {
      ++offset;
      continue;
    }

    if (scalar <= 0x20 || (scalar >= 0x7f && scalar <= 0x9f)) {
      space = !output.empty();
      offset += length;
      continue;
    }

    const auto needed = length + (space ? 1U : 0U);

    if (needed > cap - output.size()) {
      break;
    }

    if (space) {
      output += ' ';
    }

    output.append(input.substr(offset, length));
    space = false;
    offset += length;
  }

  return output;
}

class Input {
public:
  Input(const std::filesystem::path &path, const MetadataLimits &limits, std::stop_token stop)
      : stream(path, std::ios::binary), limits(limits), stop(stop) {
    checkStop(stop);

    std::error_code error;

    if (!std::filesystem::is_regular_file(path, error) || error || !stream) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot open metadata source");
    }

    size = std::filesystem::file_size(path, error);

    if (error || size > static_cast<std::uintmax_t>((std::numeric_limits<std::streamoff>::max)())) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot inspect metadata source size");
    }
  }

  void read(std::uint64_t offset, void *target, std::size_t bytes) {
    checkStop(stop);

    if (offset > size || bytes > size - offset) {
      throw MetadataFailure("Metadata source offset is outside file");
    }

    if (bytes > limits.maxReadBytes - readBytes) {
      throw MetadataFailure("Metadata source read byte limit exceeded");
    }

    if (bytes > static_cast<std::size_t>((std::numeric_limits<std::streamsize>::max)())) {
      throw MetadataFailure("Metadata source read is too large");
    }

    stream.clear();
    stream.seekg(static_cast<std::streamoff>(offset));
    stream.read(static_cast<char *>(target), static_cast<std::streamsize>(bytes));
    readBytes += bytes;

    if (!stream || static_cast<std::size_t>(stream.gcount()) != bytes) {
      throw ReaderError(ErrorCode::IO_ERROR, "Cannot read metadata source");
    }
  }

  std::string read(std::uint64_t offset, std::size_t bytes) {
    std::string result(bytes, '\0');

    read(offset, result.data(), bytes);

    return result;
  }

  std::ifstream stream;
  const MetadataLimits &limits;
  std::stop_token stop;
  std::uint64_t size{};
  std::size_t readBytes{};
};

std::uint32_t little(std::string_view bytes, std::size_t offset, std::size_t count) {
  std::uint32_t value{};

  for (std::size_t index = 0; index < count; ++index) {
    value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + index])) << (8 * index);
  }

  return value;
}

bool safePart(std::string_view name, bool directory = false) {
  if (name.empty() || name.front() == '/' || name.find_first_of("\\:\0", 0, 3) != std::string_view::npos) {
    return false;
  }

  if (directory && name.back() == '/') {
    name.remove_suffix(1);
  }

  while (!name.empty()) {
    const auto slash = name.find('/');
    const auto part = name.substr(0, slash);

    if (part.empty() || part == "." || part == "..") {
      return false;
    }

    if (slash == std::string_view::npos) {
      return true;
    }

    name.remove_prefix(slash + 1);
  }

  return false;
}

std::string_view localName(std::string_view name) {
  const auto colon = name.rfind(':');

  return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

std::string_view namespaceUri(pugi::xml_node node) {
  const std::string_view name = node.name();
  const auto colon = name.find(':');
  const auto declaration =
    colon == std::string_view::npos ? std::string("xmlns") : "xmlns:" + std::string(name.substr(0, colon));

  for (auto parent = node; parent; parent = parent.parent()) {
    if (const auto value = parent.attribute(declaration.c_str())) {
      return value.value();
    }
  }

  return {};
}

std::string_view metadataName(pugi::xml_node node) {
  const auto uri = namespaceUri(node);
  constexpr std::string_view NAMESPACES[]{"http://www.gribuser.ru/xml/fictionbook/2.0",
                                          "http://www.idpf.org/2007/opf",
                                          "http://purl.org/dc/elements/1.1/",
                                          "http://purl.org/dc/terms/",
                                          "http://schemas.openxmlformats.org/package/2006/metadata/core-properties",
                                          "urn:oasis:names:tc:opendocument:xmlns:office:1.0",
                                          "urn:oasis:names:tc:opendocument:xmlns:meta:1.0",
                                          "urn:oasis:names:tc:opendocument:xmlns:container"};

  // Namespace-free legacy metadata is tolerated; an explicitly foreign namespace
  // must not masquerade as a Dublin Core/OPF field merely by reusing its local name.
  if (!uri.empty() && std::ranges::find(NAMESPACES, uri) == std::end(NAMESPACES)) {
    return {};
  }

  return localName(node.name());
}

// Project ASCII code units for lexical boundaries without decoding document text.
// The original bytes, BOM and XML declaration still go to pugixml's encoding detector.
struct XmlBytes {
  std::size_t unit{1};
  std::size_t asciiByte{};
};

XmlBytes xmlEncoding(std::string_view bytes) {
  if (bytes.size() >= 4) {
    if (bytes.substr(0, 4) == std::string_view("\xff\xfe\0\0", 4) ||
        bytes.substr(0, 4) == std::string_view("<\0\0\0", 4)) {
      return {4, 0};
    }

    if (bytes.substr(0, 4) == std::string_view("\0\0\xfe\xff", 4) ||
        bytes.substr(0, 4) == std::string_view("\0\0\0<", 4)) {
      return {4, 3};
    }
  }

  if (bytes.size() >= 2) {
    if (bytes.substr(0, 2) == std::string_view("\xff\xfe", 2) || bytes.substr(0, 2) == std::string_view("<\0", 2)) {
      return {2, 0};
    }

    if (bytes.substr(0, 2) == std::string_view("\xfe\xff", 2) || bytes.substr(0, 2) == std::string_view("\0<", 2)) {
      return {2, 1};
    }
  }

  return {};
}

char xmlAscii(std::string_view bytes, std::size_t offset, XmlBytes encoding) {
  for (std::size_t index = 0; index < encoding.unit; ++index) {
    if (index != encoding.asciiByte && bytes[offset + index] != '\0')
      return '?';
  }

  const auto ch = static_cast<unsigned char>(bytes[offset + encoding.asciiByte]);

  return ch < 0x80 ? static_cast<char>(ch) : '?';
}

struct Description {
  std::size_t begin{};
  std::size_t end{};
};

std::optional<Description> descriptionRange(std::string_view bytes) {
  const auto encoding = xmlEncoding(bytes);
  std::string ascii;

  ascii.reserve(bytes.size() / encoding.unit);

  for (std::size_t offset = 0; offset + encoding.unit <= bytes.size(); offset += encoding.unit) {
    ascii += xmlAscii(bytes, offset, encoding);
  }

  std::optional<std::size_t> begin;
  std::vector<std::string_view> parents;

  for (std::size_t position = 0; (position = ascii.find('<', position)) != std::string::npos;) {
    if (ascii.compare(position, 4, "<!--") == 0 || ascii.compare(position, 9, "<![CDATA[") == 0) {
      const auto marker = ascii.compare(position, 4, "<!--") == 0 ? "-->" : "]]>";
      const auto end = ascii.find(marker, position);

      if (end == std::string::npos) {
        return {};
      }

      position = end + 3;
      continue;
    }

    auto end = position + 1;
    char quote{};

    for (; end < ascii.size(); ++end) {
      const auto ch = ascii[end];

      if (quote) {
        if (ch == quote) {
          quote = 0;
        }
      } else if (ch == '\'' || ch == '"') {
        quote = ch;
      } else if (ch == '>') {
        break;
      }
    }

    if (end == ascii.size()) {
      return {};
    }

    const bool closing = ascii[position + 1] == '/';
    const auto nameStart = position + (closing ? 2 : 1);
    const auto nameEnd = ascii.find_first_of(" \t\r\n/>", nameStart);
    const auto name = std::string_view(ascii).substr(nameStart, nameEnd - nameStart);

    if (name.starts_with('?') || name.starts_with('!')) {
      if (name == "!DOCTYPE") {
        throw MetadataFailure("FB2 metadata with a document type declaration is unsupported");
      }

      position = end + 1;
      continue;
    }

    if (!closing && parents.empty() && localName(name) != "FictionBook") {
      throw MetadataFailure("Invalid FB2 metadata document root");
    }

    if (localName(name) == "body" && !begin) {
      throw MetadataFailure("FB2 description is missing before body");
    }

    if (localName(name) == "description") {
      if (!closing && !begin && parents.size() == 1) {
        begin = position;
      }

      if (begin && (closing || ascii[end - 1] == '/')) {
        return Description{*begin * encoding.unit, (end + 1) * encoding.unit};
      }
    }

    if (closing) {
      if (parents.empty() || parents.back() != name) {
        throw MetadataFailure("Malformed FB2 metadata element nesting");
      }

      parents.pop_back();
    } else if (ascii[end - 1] != '/') {
      parents.push_back(name);
    }

    position = end + 1;
  }

  return {};
}

std::string xmlDescription(std::string_view prefix, const Description &range) {
  const auto encoding = xmlEncoding(prefix);
  std::string result;

  if (encoding.unit == 2) {
    result = encoding.asciiByte == 0 ? std::string("\xff\xfe", 2) : std::string("\xfe\xff", 2);
  } else if (encoding.unit == 4) {
    result = encoding.asciiByte == 0 ? std::string("\xff\xfe\0\0", 4) : std::string("\0\0\xfe\xff", 4);
  } else if (prefix.starts_with("\xef\xbb\xbf")) {
    result = "\xef\xbb\xbf";
  }

  result.append(prefix.substr(range.begin, range.end - range.begin));

  return result;
}

class Zip {
public:
  explicit Zip(Input &input) : input(input) {
    // miniz allocates the directory during init. Admit its on-disk size/count first.
    const auto tailSize =
      static_cast<std::size_t>((std::min<std::uint64_t>)(input.size, ZIP_END_BYTES + ZIP_MAX_COMMENT_BYTES));
    const auto tail = input.read(input.size - tailSize, tailSize);
    bool found{};

    if (tail.size() >= ZIP_END_BYTES) {
      for (std::size_t offset = tail.size() - ZIP_END_BYTES + 1; offset-- > 0;) {
        if (tail.compare(offset, 4, std::string_view("PK\5\6", 4)) != 0 ||
            little(tail, offset + 20, 2) != tail.size() - offset - ZIP_END_BYTES) {
          continue;
        }

        const auto count = little(tail, offset + 10, 2);
        const auto directoryBytes = little(tail, offset + 12, 4);
        const auto directoryOffset = little(tail, offset + 16, 4);

        if (little(tail, offset + 4, 2) || little(tail, offset + 6, 2) || little(tail, offset + 8, 2) != count) {
          throw MetadataFailure("Split ZIP metadata is unsupported");
        }

        if (count == 0xffff || directoryBytes == 0xffffffff || directoryOffset == 0xffffffff) {
          throw MetadataFailure("ZIP64 metadata is unsupported");
        }

        if (count > input.limits.maxZipEntries || directoryBytes > input.limits.maxMetadataBytes ||
            directoryOffset > input.size || directoryBytes > input.size - directoryOffset) {
          throw MetadataFailure("ZIP metadata directory limit exceeded");
        }

        found = true;
        break;
      }
    }

    if (!found) {
      throw MetadataFailure("Invalid ZIP end directory");
    }

    archive.m_pRead = &readCallback;
    archive.m_pIO_opaque = this;

    if (!mz_zip_reader_init(&archive, input.size, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY)) {
      rethrowCallback();
      checkAllocation();
      throw MetadataFailure("Invalid ZIP metadata directory");
    }

    initialized = true;

    try {
      const auto count = mz_zip_reader_get_num_files(&archive);

      if (count > input.limits.maxZipEntries) {
        throw MetadataFailure("ZIP metadata entry count limit exceeded");
      }

      for (mz_uint index = 0; index < count; ++index) {
        checkStop(input.stop);

        if (mz_zip_reader_is_file_encrypted(&archive, index)) {
          throw MetadataFailure("Encrypted ZIP metadata is unsupported");
        }

        const auto length = mz_zip_reader_get_filename(&archive, index, nullptr, 0);

        if (!length || length > input.limits.maxMetadataBytes) {
          throw MetadataFailure("ZIP metadata filename limit exceeded");
        }

        std::string name(length, '\0');

        if (mz_zip_reader_get_filename(&archive, index, name.data(), length) != length) {
          throw MetadataFailure("Invalid ZIP metadata filename");
        }

        name.pop_back();

        if (!safePart(name, mz_zip_reader_is_file_a_directory(&archive, index) != 0) ||
            !entries.emplace(name, index).second) {
          throw MetadataFailure("Unsafe or duplicate ZIP part name");
        }
      }
    } catch (...) {
      mz_zip_reader_end(&archive);
      initialized = false;
      throw;
    }
  }

  ~Zip() {
    if (initialized) {
      mz_zip_reader_end(&archive);
    }
  }

  Zip(const Zip &) = delete;
  Zip &operator=(const Zip &) = delete;

  bool contains(std::string_view name) const {
    return entries.contains(std::string(name));
  }

  std::string read(std::string_view name) {
    const auto found = entries.find(std::string(name));

    if (found == entries.end()) {
      throw MetadataFailure("Required metadata part is missing");
    }

    mz_zip_archive_file_stat stat{};

    if (!mz_zip_reader_file_stat(&archive, found->second, &stat) ||
        stat.m_uncomp_size > input.limits.maxMetadataBytes - metadataBytes) {
      throw MetadataFailure("ZIP expanded metadata byte limit exceeded");
    }

    const auto size = static_cast<std::size_t>(stat.m_uncomp_size);
    std::string result(size, '\0');

    if (!mz_zip_reader_extract_to_mem(&archive, found->second, result.data(), size, 0)) {
      rethrowCallback();
      checkAllocation();
      throw MetadataFailure("ZIP metadata decompression or CRC failed");
    }

    metadataBytes += size;

    return result;
  }

  std::string readFb2(std::string_view name) {
    const auto found = entries.find(std::string(name));

    if (found == entries.end()) {
      throw MetadataFailure("FB2 ZIP metadata member is missing");
    }

    Prefix sink{input.stop, input.limits.maxMetadataBytes, {}, {}, {}};
    const auto complete = mz_zip_reader_extract_to_callback(&archive, found->second, &prefixCallback, &sink, 0);

    rethrowCallback();

    if (sink.error) {
      std::rethrow_exception(sink.error);
    }

    if (sink.range) {
      return xmlDescription(sink.bytes, *sink.range);
    }

    checkAllocation();

    throw MetadataFailure(complete ? "FB2 description is missing" : "FB2 metadata prefix byte limit exceeded");
  }

  std::string readImage(std::string_view name, std::size_t cap) {
    const auto found = entries.find(std::string(name));

    if (found == entries.end()) {
      throw MetadataFailure("Cover image part is missing");
    }

    mz_zip_archive_file_stat stat{};

    if (!mz_zip_reader_file_stat(&archive, found->second, &stat) || stat.m_uncomp_size > cap) {
      throw MetadataFailure("Cover image byte limit exceeded");
    }

    std::string result(static_cast<std::size_t>(stat.m_uncomp_size), '\0');

    if (!mz_zip_reader_extract_to_mem(&archive, found->second, result.data(), result.size(), 0)) {
      rethrowCallback();
      checkAllocation();
      throw MetadataFailure("Cover image decompression or CRC failed");
    }

    return result;
  }

  std::string scanFb2(std::string_view name, std::size_t cap) {
    const auto found = entries.find(std::string(name));

    if (found == entries.end()) {
      throw MetadataFailure("FB2 ZIP member is missing");
    }

    Scan sink{input.stop, cap, {}, {}, false};
    const auto complete = mz_zip_reader_extract_to_callback(&archive, found->second, &scanCallback, &sink, 0);

    rethrowCallback();

    if (sink.error) {
      std::rethrow_exception(sink.error);
    }

    if (!complete && !sink.full) {
      checkAllocation();
      throw MetadataFailure("FB2 ZIP decompression or CRC failed");
    }

    return sink.bytes;
  }

  std::map<std::string, mz_uint> entries;

private:
  struct Scan {
    std::stop_token stop;
    std::size_t cap;
    std::string bytes;
    std::exception_ptr error;
    bool full{};
  };

  static size_t scanCallback(void *opaque, mz_uint64 offset, const void *bytes, size_t count) noexcept {
    auto &sink = *static_cast<Scan *>(opaque);

    try {
      checkStop(sink.stop);

      if (offset != sink.bytes.size()) {
        throw MetadataFailure("Invalid FB2 stream offset");
      }

      const auto admitted = (std::min)(count, sink.cap - sink.bytes.size());

      sink.bytes.append(static_cast<const char *>(bytes), admitted);
      sink.full = admitted != count;

      return sink.full ? 0 : count;
    } catch (...) {
      sink.error = std::current_exception();

      return 0;
    }
  }

  struct Prefix {
    std::stop_token stop;
    std::size_t cap;
    std::string bytes;
    std::optional<Description> range;
    std::exception_ptr error;
  };

  static size_t readCallback(void *opaque, mz_uint64 offset, void *target, size_t count) noexcept {
    auto &self = *static_cast<Zip *>(opaque);

    try {
      self.input.read(offset, target, count);

      return count;
    } catch (...) {
      self.callbackError = std::current_exception();

      return 0;
    }
  }

  static size_t prefixCallback(void *opaque, mz_uint64 offset, const void *bytes, size_t count) noexcept {
    auto &sink = *static_cast<Prefix *>(opaque);

    try {
      checkStop(sink.stop);

      if (offset != sink.bytes.size()) {
        throw MetadataFailure("Invalid FB2 metadata stream offset");
      }

      const auto admitted = (std::min)(count, sink.cap - sink.bytes.size());

      sink.bytes.append(static_cast<const char *>(bytes), admitted);
      sink.range = descriptionRange(sink.bytes);

      // Returning short stops decompression as soon as the description is available.
      return sink.range || admitted != count ? 0 : count;
    } catch (...) {
      sink.error = std::current_exception();

      return 0;
    }
  }

  void rethrowCallback() {
    if (callbackError) {
      std::rethrow_exception(callbackError);
    }
  }

  void checkAllocation() {
    if (mz_zip_get_last_error(&archive) == MZ_ZIP_ALLOC_FAILED) {
      throw std::bad_alloc();
    }
  }

  Input &input;
  mz_zip_archive archive{};
  std::exception_ptr callbackError;
  std::size_t metadataBytes{};
  bool initialized{};
};

pugi::xml_node child(pugi::xml_node parent, std::string_view name) {
  for (const auto node : parent.children()) {
    if (metadataName(node) == name) {
      return node;
    }
  }

  return {};
}

std::string attribute(pugi::xml_node node, std::string_view name) {
  for (const auto value : node.attributes()) {
    if (localName(value.name()) == name) {
      return value.value();
    }
  }

  return {};
}

std::string text(pugi::xml_node node, const MetadataLimits &limits) {
  std::string value;

  // Metadata text is bounded by the input cap. Iterative traversal avoids recursion
  // on adversarial nesting; output is independently bounded by maxTextBytes.
  auto current = node.first_child();

  while (current) {
    if (current.type() == pugi::node_pcdata || current.type() == pugi::node_cdata) {
      value += current.value();
    }

    if (current.first_child()) {
      current = current.first_child();
      continue;
    }

    while (current && current != node && !current.next_sibling()) {
      current = current.parent();
    }

    if (!current || current == node) {
      break;
    }

    current = current.next_sibling();
  }

  return cleanText(value, limits.maxTextBytes);
}

std::size_t retainedBytes(const BookMetadata &metadata, const MetadataLimits &limits) {
  std::size_t remaining = limits.maxRetainedBytes;
  auto consume = [&](const std::string &value) {
    if (value.size() > remaining) {
      throw MetadataFailure("Retained metadata byte limit exceeded");
    }

    remaining -= value.size();
  };

  for (const auto *value : {&metadata.title, &metadata.series, &metadata.volume, &metadata.language, &metadata.format,
                            &metadata.diagnostic}) {
    consume(*value);
  }

  for (const auto &author : metadata.authors) {
    consume(author);
  }

  for (const auto &identifier : metadata.identifiers) {
    consume(identifier.scheme);
    consume(identifier.value);
  }

  return limits.maxRetainedBytes - remaining;
}

void admitRetained(const BookMetadata &metadata, const MetadataLimits &limits, std::size_t added,
                   std::size_t removed = 0) {
  const auto current = retainedBytes(metadata, limits);

  if (added > limits.maxRetainedBytes - (current - removed)) {
    throw MetadataFailure("Retained metadata byte limit exceeded");
  }
}

void assign(std::string &target, std::string value, BookMetadata &metadata, const MetadataLimits &limits) {
  if (!value.empty()) {
    admitRetained(metadata, limits, value.size(), target.size());
    target = std::move(value);
    metadata.embedded = true;
  }
}

void addAuthor(BookMetadata &metadata, std::string author, const MetadataLimits &limits) {
  if (!author.empty()) {
    if (metadata.authors.size() >= limits.maxAuthors) {
      throw MetadataFailure("Metadata author count limit exceeded");
    }

    admitRetained(metadata, limits, author.size());
    metadata.authors.push_back(std::move(author));
    metadata.embedded = true;
  }
}

void addIdentifier(BookMetadata &metadata, std::string scheme, std::string value, const MetadataLimits &limits) {
  if (!value.empty()) {
    if (metadata.identifiers.size() >= limits.maxIdentifiers) {
      throw MetadataFailure("Metadata identifier count limit exceeded");
    }

    const auto remaining = limits.maxRetainedBytes - retainedBytes(metadata, limits);

    if (scheme.size() > remaining || value.size() > remaining - scheme.size()) {
      throw MetadataFailure("Retained metadata byte limit exceeded");
    }

    metadata.identifiers.push_back({std::move(scheme), std::move(value)});
    metadata.embedded = true;
  }
}

pugi::xml_node parse(pugi::xml_document &document, std::string_view bytes) {
  const auto result = document.load_buffer(bytes.data(), bytes.size(), pugi::parse_default, pugi::encoding_auto);

  if (result.status == pugi::status_out_of_memory) {
    throw std::bad_alloc();
  }

  if (!result) {
    throw MetadataFailure("Malformed XML metadata");
  }

  return document.document_element();
}

void admitFb2Description(std::string_view bytes, const Description &range, std::size_t maxBytes, std::stop_token stop);

void parseFb2(std::string_view bytes, BookMetadata &metadata, const MetadataLimits &limits, std::stop_token stop) {
  admitFb2Description(bytes, {0, bytes.size()}, limits.maxMetadataBytes, stop);

  pugi::xml_document document;
  const auto description = parse(document, bytes);
  const auto info = child(description, "title-info");

  if (metadataName(description) != "description" || !info) {
    throw MetadataFailure("FB2 title-info metadata is missing");
  }

  assign(metadata.title, text(child(info, "book-title"), limits), metadata, limits);
  assign(metadata.language, text(child(info, "lang"), limits), metadata, limits);

  for (const auto node : info.children()) {
    checkStop(stop);

    if (metadataName(node) == "author") {
      std::string author;

      for (const auto part : {"first-name", "middle-name", "last-name"}) {
        const auto value = text(child(node, part), limits);

        if (!value.empty()) {
          if (!author.empty()) {
            author += ' ';
          }

          author += value;
        }
      }

      if (author.empty()) {
        author = text(child(node, "nickname"), limits);
      }

      addAuthor(metadata, cleanText(author, limits.maxTextBytes), limits);
    } else if (metadataName(node) == "sequence" && metadata.series.empty()) {
      assign(metadata.series, cleanText(attribute(node, "name"), limits.maxTextBytes), metadata, limits);
      assign(metadata.volume, cleanText(attribute(node, "number"), limits.maxTextBytes), metadata, limits);
    }
  }

  addIdentifier(metadata, "ISBN", text(child(child(description, "publish-info"), "isbn"), limits), limits);
  addIdentifier(metadata, "FB2", text(child(child(description, "document-info"), "id"), limits), limits);
}

void parseCore(std::string_view bytes, BookMetadata &metadata, const MetadataLimits &limits, std::stop_token stop,
               bool odt) {
  pugi::xml_document document;
  auto root = parse(document, bytes);

  if (odt) {
    if (metadataName(root) != "document-meta") {
      throw MetadataFailure("Invalid ODT metadata root");
    }

    root = child(root, "meta");
  } else if (metadataName(root) != "coreProperties") {
    throw MetadataFailure("Invalid DOCX metadata root");
  }

  for (const auto node : root.children()) {
    checkStop(stop);

    const auto name = metadataName(node);
    auto value = text(node, limits);

    if (name == "title") {
      assign(metadata.title, std::move(value), metadata, limits);
    } else if (name == "creator" || (odt && name == "initial-creator")) {
      addAuthor(metadata, std::move(value), limits);
    } else if (name == "language") {
      assign(metadata.language, std::move(value), metadata, limits);
    } else if (name == "identifier") {
      addIdentifier(metadata, "", std::move(value), limits);
    }
  }
}

void parseOpf(std::string_view bytes, BookMetadata &metadata, const MetadataLimits &limits, std::stop_token stop) {
  pugi::xml_document document;
  const auto package = parse(document, bytes);
  const auto fields = child(package, "metadata");

  if (metadataName(package) != "package" || !fields) {
    throw MetadataFailure("EPUB package metadata is missing");
  }

  std::string collectionId;
  bool titleSelected{};
  std::map<std::string, std::size_t> identifierIds;

  for (const auto node : fields.children()) {
    checkStop(stop);

    const auto name = metadataName(node);
    auto value = text(node, limits);

    if (name == "title" && !value.empty()) {
      if (!titleSelected) {
        assign(metadata.title, std::move(value), metadata, limits);
        titleSelected = true;
      }
    } else if (name == "creator") {
      addAuthor(metadata, std::move(value), limits);
    } else if (name == "language") {
      assign(metadata.language, std::move(value), metadata, limits);
    } else if (name == "identifier") {
      auto scheme = cleanText(attribute(node, "scheme"), limits.maxTextBytes);

      if (scheme.empty() && lower(value).starts_with("urn:isbn:")) {
        scheme = "ISBN";
      }

      if (!value.empty()) {
        const auto id = attribute(node, "id");

        addIdentifier(metadata, std::move(scheme), std::move(value), limits);

        if (!id.empty()) {
          identifierIds.emplace(id, metadata.identifiers.size() - 1);
        }
      }
    } else if (name == "meta") {
      const auto metaName = attribute(node, "name");
      const auto property = attribute(node, "property");
      const auto content = cleanText(attribute(node, "content"), limits.maxTextBytes);

      if (metaName == "calibre:series") {
        assign(metadata.series, content, metadata, limits);
      } else if (metaName == "calibre:series_index") {
        assign(metadata.volume, content, metadata, limits);
      } else if (property == "belongs-to-collection" && metadata.series.empty()) {
        assign(metadata.series, std::move(value), metadata, limits);
        collectionId = attribute(node, "id");
      }
    }
  }

  // EPUB 3 identifier schemes and collection positions may precede the values they refine.
  for (const auto node : fields.children()) {
    checkStop(stop);

    if (metadataName(node) != "meta") {
      continue;
    }

    if (!collectionId.empty() && attribute(node, "refines") == "#" + collectionId &&
        attribute(node, "property") == "group-position") {
      assign(metadata.volume, text(node, limits), metadata, limits);
    }

    auto refines = attribute(node, "refines");

    if (attribute(node, "property") == "identifier-type" && refines.starts_with('#')) {
      refines.erase(0, 1);

      if (const auto found = identifierIds.find(refines); found != identifierIds.end()) {
        auto value = text(node, limits);

        // EPUB's ONIX codelist 5 value 15 denotes ISBN-13, 02 denotes ISBN-10.
        if (attribute(node, "scheme") == "onix:codelist5" && (value == "15" || value == "02")) {
          value = "ISBN";
        }

        assign(metadata.identifiers[found->second].scheme, std::move(value), metadata, limits);
      }
    }
  }
}

std::string decodeUriPart(std::string value) {
  auto hex = [](unsigned char ch) -> int {
    if (ch >= '0' && ch <= '9') {
      return ch - '0';
    }

    ch = static_cast<unsigned char>(std::tolower(ch));

    return ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
  };
  std::string decoded;

  for (std::size_t index = 0; index < value.size(); ++index) {
    if (value[index] != '%') {
      decoded += value[index];
      continue;
    }

    if (index + 2 >= value.size()) {
      throw MetadataFailure("Malformed EPUB rootfile URI");
    }

    const auto high = hex(static_cast<unsigned char>(value[index + 1]));
    const auto low = hex(static_cast<unsigned char>(value[index + 2]));

    if (high < 0 || low < 0) {
      throw MetadataFailure("Malformed EPUB rootfile URI");
    }

    decoded += static_cast<char>(high * 16 + low);
    index += 2;
  }

  if (!safePart(decoded) || decoded.find_first_of("?#") != std::string::npos) {
    throw MetadataFailure("Unsafe EPUB rootfile part name");
  }

  return decoded;
}

void readZip(Input &input, BookMetadata &metadata) {
  Zip zip(input);

  if (zip.contains("META-INF/container.xml")) {
    metadata.format = "EPUB";

    pugi::xml_document container;
    const auto root = parse(container, zip.read("META-INF/container.xml"));

    if (metadataName(root) != "container") {
      throw MetadataFailure("Invalid EPUB container metadata root");
    }

    const auto files = child(root, "rootfiles");
    auto rootfile = child(files, "rootfile");

    if (!rootfile) {
      throw MetadataFailure("EPUB rootfile metadata is missing");
    }

    const auto name = decodeUriPart(attribute(rootfile, "full-path"));

    parseOpf(zip.read(name), metadata, input.limits, input.stop);
  } else if (zip.contains("word/document.xml") || metadata.format == "DOCX") {
    metadata.format = "DOCX";
    parseCore(zip.read("docProps/core.xml"), metadata, input.limits, input.stop, false);
  } else if (zip.contains("meta.xml") && (zip.contains("content.xml") || zip.contains("mimetype"))) {
    metadata.format = "ODT";
    parseCore(zip.read("meta.xml"), metadata, input.limits, input.stop, true);
  } else {
    for (const auto &[name, index] : zip.entries) {
      (void)index;

      if (lower(name).ends_with(".fb2")) {
        metadata.format = "FB2.ZIP";
        parseFb2(zip.readFb2(name), metadata, input.limits, input.stop);

        return;
      }
    }

    throw MetadataFailure("No supported embedded metadata in ZIP container");
  }
}

void readFb2(Input &input, BookMetadata &metadata) {
  std::string prefix;

  while (prefix.size() < input.size && prefix.size() < input.limits.maxMetadataBytes) {
    const auto bytes = static_cast<std::size_t>(
      (std::min<std::uint64_t>)(READ_CHUNK_BYTES,
                                (std::min<std::uint64_t>)(input.size - prefix.size(),
                                                          input.limits.maxMetadataBytes - prefix.size())));

    prefix += input.read(prefix.size(), bytes);

    if (const auto range = descriptionRange(prefix)) {
      parseFb2(xmlDescription(prefix, *range), metadata, input.limits, input.stop);

      return;
    }
  }

  throw MetadataFailure("FB2 description missing or metadata prefix byte limit exceeded");
}

void readMetadata(Input &input, BookMetadata &metadata) {
  const auto head = input.read(0, static_cast<std::size_t>((std::min<std::uint64_t>)(input.size, READ_CHUNK_BYTES)));

  if (head.starts_with("PK\3\4") || head.starts_with("PK\5\6") || head.starts_with("PK\7\10")) {
    readZip(input, metadata);

    return;
  }

  if (head.starts_with("%PDF-")) {
    metadata.format = "PDF";
  } else if (head.starts_with("AT&TFORM")) {
    metadata.format = "DjVu";
  } else if (head.starts_with(std::string_view("\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8))) {
    metadata.format = "DOC";
  } else if (head.starts_with("ITSF")) {
    metadata.format = "CHM";
  } else if (head.starts_with("{\\rtf")) {
    metadata.format = "RTF";
  } else if (head.starts_with("Rar!")) {
    metadata.format = "CBR";
  } else if (head.starts_with(std::string_view("7z\xbc\xaf\x27\x1c", 6))) {
    metadata.format = "CB7";
  } else if (head.size() >= 68 && head.substr(60, 8) == "BOOKMOBI") {
    metadata.format = "MOBI";
  } else {
    const auto encoding = xmlEncoding(head);
    std::string ascii;

    for (std::size_t offset = 0; offset + encoding.unit <= head.size(); offset += encoding.unit) {
      ascii += xmlAscii(head, offset, encoding);
    }

    if (ascii.find("FictionBook") != std::string::npos || metadata.format == "FB2") {
      metadata.format = "FB2";
      readFb2(input, metadata);

      return;
    }
  }

  metadata.diagnostic = "Embedded metadata extraction is unavailable for this format; filename fallback used";
}

std::string detailsText(pugi::xml_node node, std::size_t cap) {
  std::string result;
  auto current = node.first_child();
  bool separator{};

  while (current && result.size() < cap) {
    if (current.type() == pugi::node_pcdata || current.type() == pugi::node_cdata) {
      auto value = cleanText(current.value(), cap - result.size());

      if (!value.empty()) {
        if (separator && !result.empty() && result.size() < cap) {
          result += '\n';
        } else if (!result.empty() && result.back() != '\n' && result.size() < cap) {
          result += ' ';
        }

        if (value.size() <= cap - result.size()) {
          result += value;
        } else {
          result += cleanText(value, cap - result.size());
        }

        separator = false;
      }
    }

    if (current.first_child()) {
      if (localName(current.name()) == "p" && !result.empty()) {
        separator = true;
      }
      current = current.first_child();
      continue;
    }

    while (current && current != node && !current.next_sibling()) {
      current = current.parent();
    }

    if (!current || current == node) {
      break;
    }

    current = current.next_sibling();
  }

  return result;
}

std::vector<std::uint8_t> decodeCover(pugi::xml_node binary, std::size_t cap, std::stop_token stop) {
  std::vector<std::uint8_t> result;
  std::array<unsigned, 4> quartet{};
  std::size_t count{};
  bool ended{};

  for (const auto node : binary.children()) {
    if (node.type() != pugi::node_pcdata && node.type() != pugi::node_cdata) {
      throw MetadataFailure("FB2 cover must contain base64 text only");
    }

    for (const unsigned char ch : std::string_view(node.value())) {
      checkStop(stop);

      if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
        continue;
      }
      if (ended) {
        throw MetadataFailure("Data follows FB2 cover padding");
      }

      unsigned value{};

      if (ch >= 'A' && ch <= 'Z')
        value = ch - 'A';
      else if (ch >= 'a' && ch <= 'z')
        value = ch - 'a' + 26;
      else if (ch >= '0' && ch <= '9')
        value = ch - '0' + 52;
      else if (ch == '+')
        value = 62;
      else if (ch == '/')
        value = 63;
      else if (ch == '=')
        value = 64;
      else
        throw MetadataFailure("Invalid FB2 cover base64 character");

      quartet[count++] = value;

      if (count != 4) {
        continue;
      }
      if (quartet[0] == 64 || quartet[1] == 64 || (quartet[2] == 64 && quartet[3] != 64) ||
          (quartet[2] == 64 && (quartet[1] & 15)) || (quartet[3] == 64 && quartet[2] != 64 && (quartet[2] & 3))) {
        throw MetadataFailure("Invalid FB2 cover base64 padding");
      }

      const auto bytes = quartet[2] == 64 ? 1U : quartet[3] == 64 ? 2U : 3U;

      if (bytes > cap - result.size()) {
        throw MetadataFailure("Cover image byte limit exceeded");
      }

      result.push_back(static_cast<std::uint8_t>((quartet[0] << 2) | (quartet[1] >> 4)));
      if (bytes > 1)
        result.push_back(static_cast<std::uint8_t>((quartet[1] << 4) | (quartet[2] >> 2)));
      if (bytes > 2)
        result.push_back(static_cast<std::uint8_t>((quartet[2] << 6) | quartet[3]));
      ended = bytes != 3;
      count = 0;
    }
  }

  if (count || result.empty()) {
    throw MetadataFailure("Invalid FB2 cover base64 length");
  }

  return result;
}

void admitFb2Description(std::string_view bytes, const Description &range, std::size_t maxBytes, std::stop_token stop) {
  constexpr std::size_t MAX_XML_DEPTH = 64;
  constexpr std::size_t MAX_XML_NODES = 20000;

  if (range.end < range.begin || range.end > bytes.size() || range.end - range.begin > maxBytes) {
    throw MetadataFailure("FB2 description exceeds the metadata byte limit");
  }

  const auto encoding = xmlEncoding(bytes);
  std::string ascii;
  ascii.reserve((range.end - range.begin) / encoding.unit);

  for (std::size_t offset = range.begin; offset + encoding.unit <= range.end; offset += encoding.unit) {
    ascii += xmlAscii(bytes, offset, encoding);
  }

  std::size_t depth{}, nodes{};
  for (std::size_t pos = 0; (pos = ascii.find('<', pos)) != std::string::npos;) {
    checkStop(stop);

    if (++nodes > MAX_XML_NODES)
      throw MetadataFailure("FB2 description XML node limit exceeded");
    if (ascii.compare(pos, 4, "<!--") == 0 || ascii.compare(pos, 9, "<![CDATA[") == 0) {
      const auto end = ascii.find(ascii[pos + 2] == '-' ? "-->" : "]]>", pos);
      if (end == std::string::npos)
        throw MetadataFailure("Malformed FB2 description XML");
      pos = end + 3;
      continue;
    }

    auto end = pos + 1;
    char quote{};
    for (; end < ascii.size(); ++end) {
      const char ch = ascii[end];
      if (quote) {
        if (ch == quote)
          quote = 0;
      } else if (ch == '\'' || ch == '"') {
        quote = ch;
      } else if (ch == '>') {
        break;
      }
    }
    if (end == ascii.size() || pos + 1 >= ascii.size())
      throw MetadataFailure("Malformed FB2 description XML");
    if (ascii[pos + 1] == '/') {
      if (!depth)
        throw MetadataFailure("Malformed FB2 description XML");
      --depth;
    } else if (ascii[pos + 1] != '?' && ascii[pos + 1] != '!' && ascii[end - 1] != '/') {
      if (++depth > MAX_XML_DEPTH)
        throw MetadataFailure("FB2 description XML depth limit exceeded");
    }
    pos = end + 1;
  }

  if (depth)
    throw MetadataFailure("Malformed FB2 description XML");
}

void readFb2Details(std::string_view bytes, BookDetails &details, const BookDetailsLimits &limits,
                    std::stop_token stop) {
  const auto range = descriptionRange(bytes);

  if (!range) {
    throw MetadataFailure("FB2 description exceeds the details read limit");
  }

  admitFb2Description(bytes, *range, limits.metadata.maxMetadataBytes, stop);

  pugi::xml_document description;
  const auto root = parse(description, xmlDescription(bytes, *range));
  const auto info = child(root, "title-info");

  details.description = detailsText(child(info, "annotation"), limits.maxDescriptionBytes);

  const auto image = child(child(info, "coverpage"), "image");
  const auto href = attribute(image, "href");

  if (href.empty()) {
    return;
  }
  if (href.front() != '#' || href.size() == 1) {
    throw MetadataFailure("FB2 cover is not a local binary reference");
  }

  const auto encoding = xmlEncoding(bytes);
  std::string ascii;
  ascii.reserve(bytes.size() / encoding.unit);

  for (std::size_t offset = 0; offset + encoding.unit <= bytes.size(); offset += encoding.unit) {
    ascii += xmlAscii(bytes, offset, encoding);
  }

  // Scan tags rather than parsing the body. Only direct children of FictionBook
  // are eligible; comments and CDATA cannot forge a binary element.
  std::vector<std::string> parents;
  for (std::size_t pos = 0; (pos = ascii.find('<', pos)) != std::string::npos;) {
    checkStop(stop);
    if (ascii.compare(pos, 4, "<!--") == 0 || ascii.compare(pos, 9, "<![CDATA[") == 0) {
      const auto end = ascii.find(ascii[pos + 2] == '-' ? "-->" : "]]>", pos);
      if (end == std::string::npos)
        break;
      pos = end + 3;
      continue;
    }
    auto end = pos + 1;
    char quote{};
    for (; end < ascii.size(); ++end) {
      const char ch = ascii[end];
      if (quote) {
        if (ch == quote)
          quote = 0;
      } else if (ch == '\'' || ch == '"')
        quote = ch;
      else if (ch == '>')
        break;
    }
    if (end == ascii.size() || pos + 1 >= ascii.size())
      break;
    const bool closing = ascii[pos + 1] == '/';
    const auto start = pos + (closing ? 2U : 1U);
    const auto nameEnd = ascii.find_first_of(" \t\r\n/>", start);
    const auto name = std::string_view(ascii).substr(start, nameEnd - start);
    if (name.starts_with('?') || name.starts_with('!')) {
      pos = end + 1;
      continue;
    }
    if (!closing && parents.size() == 1 && localName(name) == "binary") {
      const std::string closingTag = "</" + std::string(name) + ">";
      const auto close = ascii.find(closingTag, end + 1);
      if (close == std::string::npos)
        break;
      const Description part{pos * encoding.unit, (close + closingTag.size()) * encoding.unit};
      pugi::xml_document binaryDoc;
      const auto binary = parse(binaryDoc, xmlDescription(bytes, part));
      if (attribute(binary, "id") == href.substr(1)) {
        const auto type = lower(attribute(binary, "content-type"));
        if (type != "image/png" && type != "image/jpeg") {
          throw MetadataFailure("FB2 cover image type is unsupported");
        }
        details.cover = Resource{decodeCover(binary, limits.maxCoverBytes, stop), type};
        return;
      }
      pos = close + closingTag.size();
      continue;
    }
    if (closing) {
      if (parents.empty() || parents.back() != name)
        throw MetadataFailure("Malformed FB2 element nesting");
      parents.pop_back();
    } else if (ascii[end - 1] != '/') {
      if (parents.size() >= 128)
        throw MetadataFailure("FB2 details nesting limit exceeded");
      parents.emplace_back(name);
    }
    pos = end + 1;
  }

  throw MetadataFailure("Referenced FB2 cover is missing or beyond the details read limit");
}

std::string epubCoverPart(std::string_view package, std::string_view href) {
  constexpr std::size_t MAX_PATH_BYTES = 8192;
  constexpr std::size_t MAX_PATH_SEGMENTS = 256;

  if (href.empty() || href.size() > MAX_PATH_BYTES || href.front() == '/' ||
      href.find_first_of("\\:?#") != std::string_view::npos) {
    throw MetadataFailure("Unsafe EPUB cover URI");
  }

  auto hex = [](unsigned char ch) -> int {
    if (ch >= '0' && ch <= '9')
      return ch - '0';
    if (ch >= 'A' && ch <= 'F')
      return ch - 'A' + 10;
    if (ch >= 'a' && ch <= 'f')
      return ch - 'a' + 10;
    return -1;
  };
  std::string decoded;
  decoded.reserve(href.size());

  for (std::size_t index = 0; index < href.size(); ++index) {
    unsigned char value = static_cast<unsigned char>(href[index]);

    if (value == '%') {
      if (index + 2 >= href.size())
        throw MetadataFailure("Malformed EPUB cover URI");
      const auto high = hex(static_cast<unsigned char>(href[index + 1]));
      const auto low = hex(static_cast<unsigned char>(href[index + 2]));
      if (high < 0 || low < 0)
        throw MetadataFailure("Malformed EPUB cover URI");
      value = static_cast<unsigned char>(high * 16 + low);
      index += 2;

      // Separators must be explicit, so URI and archive path have one structure.
      if (value == '/' || value == '\\' || value == '%')
        throw MetadataFailure("Ambiguous EPUB cover URI encoding");
    }

    if (value < 0x20 || value == 0x7f || value == '\\' || value == ':' || value == '?' || value == '#')
      throw MetadataFailure("Unsafe EPUB cover URI");
    decoded += static_cast<char>(value);
  }

  std::vector<std::string_view> parts;
  std::size_t steps{};
  const auto slash = package.rfind('/');
  const auto base = slash == std::string_view::npos ? std::string_view{} : package.substr(0, slash);
  auto appendParts = [&](std::string_view path, bool relative) {
    while (!path.empty()) {
      const auto end = path.find('/');
      const auto part = path.substr(0, end);
      if (part.empty())
        throw MetadataFailure("Ambiguous EPUB cover path");
      if (++steps > MAX_PATH_SEGMENTS)
        throw MetadataFailure("EPUB cover path depth limit exceeded");
      if (relative && part == ".") {
        // The current directory leaves the accumulated path unchanged.
      } else if (relative && part == "..") {
        if (parts.empty())
          throw MetadataFailure("EPUB cover escapes the archive root");
        parts.pop_back();
      } else {
        if (parts.size() >= MAX_PATH_SEGMENTS)
          throw MetadataFailure("EPUB cover path depth limit exceeded");
        parts.push_back(part);
      }
      if (end == std::string_view::npos)
        break;
      path.remove_prefix(end + 1);
      if (path.empty())
        throw MetadataFailure("Invalid EPUB cover path");
    }
  };
  appendParts(base, false);
  appendParts(decoded, true);

  std::string result;
  for (const auto part : parts) {
    const auto separator = result.empty() ? 0U : 1U;
    if (separator > MAX_PATH_BYTES - result.size() || part.size() > MAX_PATH_BYTES - result.size() - separator)
      throw MetadataFailure("EPUB cover path length limit exceeded");
    if (separator)
      result += '/';
    result.append(part);
  }
  if (!safePart(result))
    throw MetadataFailure("Unsafe EPUB cover part name");
  return result;
}

void readEpubDetails(Zip &zip, BookDetails &details, const BookDetailsLimits &limits) {
  pugi::xml_document container;
  const auto root = parse(container, zip.read("META-INF/container.xml"));
  const auto rootfile = child(child(root, "rootfiles"), "rootfile");
  if (metadataName(root) != "container" || !rootfile)
    throw MetadataFailure("Invalid EPUB container metadata");
  const auto name = decodeUriPart(attribute(rootfile, "full-path"));
  pugi::xml_document package;
  const auto document = parse(package, zip.read(name));
  const auto fields = child(document, "metadata");
  const auto manifest = child(document, "manifest");
  if (metadataName(document) != "package" || !fields || !manifest)
    throw MetadataFailure("Invalid EPUB package metadata");

  details.description = detailsText(child(fields, "description"), limits.maxDescriptionBytes);
  std::string coverId;
  for (const auto node : fields.children()) {
    if (metadataName(node) == "meta" && attribute(node, "name") == "cover")
      coverId = attribute(node, "content");
  }
  pugi::xml_node chosen;
  pugi::xml_node legacyCover;
  for (const auto node : manifest.children()) {
    if (metadataName(node) != "item")
      continue;
    std::istringstream properties(attribute(node, "properties"));
    for (std::string property; properties >> property;) {
      if (property == "cover-image") {
        chosen = node;
        break;
      }
    }
    if (chosen)
      break;
    if (!coverId.empty() && attribute(node, "id") == coverId)
      legacyCover = node;
  }
  if (!chosen)
    chosen = legacyCover;
  if (!chosen)
    return;
  const auto type = lower(attribute(chosen, "media-type"));
  if (type != "image/png" && type != "image/jpeg")
    throw MetadataFailure("EPUB cover image type is unsupported");
  const auto part = epubCoverPart(name, attribute(chosen, "href"));
  const auto data = zip.readImage(part, limits.maxCoverBytes);
  if (data.empty())
    throw MetadataFailure("EPUB cover image is empty");
  details.cover = Resource{std::vector<std::uint8_t>(data.begin(), data.end()), type};
}

void readDetails(Input &input, BookDetails &details, const BookDetailsLimits &limits) {
  const auto count = static_cast<std::size_t>((std::min<std::uint64_t>)(input.size, READ_CHUNK_BYTES));
  const auto head = input.read(0, count);
  if (head.starts_with("PK\3\4") || head.starts_with("PK\5\6") || head.starts_with("PK\7\10")) {
    Zip zip(input);
    if (zip.contains("META-INF/container.xml")) {
      readEpubDetails(zip, details, limits);
      return;
    }
    for (const auto &[name, index] : zip.entries) {
      (void)index;
      if (lower(name).ends_with(".fb2")) {
        readFb2Details(zip.scanFb2(name, limits.maxReadBytes), details, limits, input.stop);
        return;
      }
    }
    throw MetadataFailure("Description and cover are unavailable for this ZIP format");
  }
  if (details.metadata.format != "FB2") {
    throw MetadataFailure("Description and cover extraction is unavailable for this format");
  }
  const auto admitted = (std::min<std::uint64_t>)(input.size, input.limits.maxReadBytes - input.readBytes);
  auto bytes = input.read(0, static_cast<std::size_t>(admitted));
  readFb2Details(bytes, details, limits, input.stop);
}

void diagnoseFallback(BookMetadata &metadata, std::string_view diagnostic, const MetadataLimits &limits) {
  metadata.format = cleanText(metadata.format, limits.maxRetainedBytes);

  const auto remaining = limits.maxRetainedBytes - metadata.format.size();

  metadata.diagnostic = cleanText(diagnostic, (std::min)(MAX_DIAGNOSTIC_BYTES, remaining));
  metadata.title = cleanText(metadata.title, remaining - metadata.diagnostic.size());
}
} // namespace

BookMetadata readBookMetadata(const std::filesystem::path &path, const MetadataLimits &limits, std::stop_token stop) {
  Input input(path, limits, stop);
  BookMetadata fallback;
  const auto stem = path.stem().u8string();

  fallback.title =
    cleanText(std::string_view(reinterpret_cast<const char *>(stem.data()), stem.size()), limits.maxTextBytes);
  fallback.format = extensionFormat(path);

  auto metadata = fallback;

  try {
    readMetadata(input, metadata);
    checkStop(stop);

    if (!metadata.embedded && metadata.diagnostic.empty()) {
      metadata.diagnostic = "Embedded bibliographic fields are missing; filename fallback used";
    }

    metadata.diagnostic = cleanText(metadata.diagnostic, MAX_DIAGNOSTIC_BYTES);
    (void)retainedBytes(metadata, limits);

    return metadata;
  } catch (const MetadataFailure &error) {
    fallback.format = metadata.format;
    diagnoseFallback(fallback, error.what(), limits);
    checkStop(stop);

    return fallback;
  }
}

BookDetails readBookDetails(const std::filesystem::path &path, const BookDetailsLimits &limits, std::stop_token stop) {
  auto metadataLimits = limits.metadata;
  metadataLimits.maxReadBytes = (std::min)(metadataLimits.maxReadBytes, limits.maxReadBytes);
  Input input(path, metadataLimits, stop);
  BookDetails details;
  const auto stem = path.stem().u8string();
  BookMetadata fallback;
  fallback.title =
    cleanText(std::string_view(reinterpret_cast<const char *>(stem.data()), stem.size()), metadataLimits.maxTextBytes);
  fallback.format = extensionFormat(path);
  details.metadata = fallback;

  try {
    readMetadata(input, details.metadata);
    checkStop(stop);
    if (!details.metadata.embedded && details.metadata.diagnostic.empty()) {
      details.metadata.diagnostic = "Embedded bibliographic fields are missing; filename fallback used";
    }
    details.metadata.diagnostic = cleanText(details.metadata.diagnostic, MAX_DIAGNOSTIC_BYTES);
    (void)retainedBytes(details.metadata, metadataLimits);
  } catch (const MetadataFailure &error) {
    fallback.format = details.metadata.format;
    diagnoseFallback(fallback, error.what(), metadataLimits);
    details.metadata = std::move(fallback);
  }

  checkStop(stop);
  auto detailsLimits = limits.metadata;
  detailsLimits.maxReadBytes = limits.maxReadBytes - input.readBytes;

  try {
    Input detailsInput(path, detailsLimits, stop);
    readDetails(detailsInput, details, limits);
    checkStop(stop);
  } catch (const MetadataFailure &error) {
    details.diagnostic = cleanText(error.what(), MAX_DIAGNOSTIC_BYTES);
    checkStop(stop);
  }

  return details;
}

bool isLibraryBookPath(const std::filesystem::path &path) {
  std::error_code error;

  return std::filesystem::is_regular_file(path, error) && !error && extensionFormat(path) != "Unknown";
}
} // namespace reader
