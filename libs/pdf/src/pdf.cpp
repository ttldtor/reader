// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader_pdf/pdf.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

namespace reader_pdf {
namespace {
[[noreturn]] void fail(ErrorCode code, std::string message) {
  throw Error(code, std::move(message));
}

void cancelled(std::stop_token stop) {
  if (stop.stop_requested()) {
    fail(ErrorCode::CANCELLED, "PDF operation was cancelled");
  }
}

struct Budget {
  Limits limits;
  std::stop_token stop;
  std::size_t work{};
  std::size_t nodes{};
  std::size_t syntax{};

  void charge(std::size_t amount = 1) {
    cancelled(stop);

    if (amount > limits.maxWorkUnits - work) {
      fail(ErrorCode::LIMIT, "PDF work limit exceeded");
    }

    work += amount;
  }

  void allocate(std::size_t bytes) {
    if (bytes > limits.maxSyntaxBytes - syntax) {
      fail(ErrorCode::LIMIT, "PDF syntax limit exceeded");
    }

    syntax += bytes;
  }

  // Charge before growing token storage, including headroom for string growth.
  void append(std::string &text, char byte) {
    constexpr std::size_t TOKEN_BYTE_COST = 4;
    allocate(TOKEN_BYTE_COST);
    text += byte;
  }

  void value() {
    charge();

    if (nodes >= limits.maxObjects) {
      fail(ErrorCode::LIMIT, "PDF syntax value limit exceeded");
    }

    ++nodes;
    allocate(512);
  }
};

bool space(unsigned char ch) {
  return ch == 0 || ch == 9 || ch == 10 || ch == 12 || ch == 13 || ch == 32;
}

bool delimiter(unsigned char ch) {
  return space(ch) || ch == '(' || ch == ')' || ch == '<' || ch == '>' || ch == '[' || ch == ']' || ch == '{' ||
         ch == '}' || ch == '/' || ch == '%';
}

int hex(char ch) {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }

  if (ch >= 'a' && ch <= 'f') {
    return ch - 'a' + 10;
  }

  if (ch >= 'A' && ch <= 'F') {
    return ch - 'A' + 10;
  }

  return -1;
}

struct Ref {
  std::size_t object{};
  std::size_t generation{};
  auto operator<=>(const Ref &) const = default;
};

enum class Kind {
  NUMBER,
  NAME,
  STRING,
  ARRAY,
  DICTIONARY,
  REFERENCE,
  BOOLEAN,
  NULL_VALUE
};

struct Value {
  Kind kind{Kind::NULL_VALUE};
  double number{};
  std::string text;
  std::vector<Value> array;
  std::map<std::string, Value, std::less<>> dictionary;
  Ref ref;
};

class Lexer {
public:
  Lexer(std::string_view input, Budget &budget, std::size_t position = 0)
      : input(input), budget(budget), position(position) {
  }

  std::string_view input;
  Budget &budget;
  std::size_t position{};

  void skip() {
    while (position < input.size()) {
      if (space(static_cast<unsigned char>(input[position]))) {
        budget.charge();
        ++position;
      } else if (input[position] == '%') {
        while (position < input.size() && input[position] != '\r' && input[position] != '\n') {
          budget.charge();
          ++position;
        }
      } else {
        break;
      }
    }
  }

  bool take(std::string_view text) {
    skip();

    if (input.substr(position).starts_with(text) &&
        (position + text.size() == input.size() ||
         delimiter(static_cast<unsigned char>(input[position + text.size()])))) {
      budget.charge(text.size());
      position += text.size();

      return true;
    }

    return false;
  }

  std::string_view word() {
    skip();
    const auto start = position;

    while (position < input.size() && !delimiter(static_cast<unsigned char>(input[position]))) {
      budget.charge();
      ++position;
    }

    if (start == position) {
      fail(ErrorCode::INVALID, "Expected PDF token");
    }

    return input.substr(start, position - start);
  }

  std::size_t integer() {
    const auto token = word();
    std::size_t value{};
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value);

    if (error != std::errc{} || end != token.data() + token.size()) {
      fail(ErrorCode::INVALID, "Expected nonnegative PDF integer");
    }

    return value;
  }

  std::string name() {
    skip();

    if (position == input.size() || input[position++] != '/') {
      fail(ErrorCode::INVALID, "Expected PDF name");
    }

    std::string result;

    while (position < input.size() && !delimiter(static_cast<unsigned char>(input[position]))) {
      budget.charge();
      const auto ch = input[position++];

      if (ch == '#') {
        if (input.size() - position < 2 || hex(input[position]) < 0 || hex(input[position + 1]) < 0) {
          fail(ErrorCode::INVALID, "Invalid PDF name escape");
        }

        budget.append(result, static_cast<char>(hex(input[position]) * 16 + hex(input[position + 1])));
        position += 2;
      } else {
        budget.append(result, ch);
      }
    }

    return result;
  }

  Value parse(std::size_t depth = 0) {
    budget.value();

    if (depth >= budget.limits.maxDepth) {
      fail(ErrorCode::LIMIT, "PDF syntax nesting limit exceeded");
    }

    skip();

    if (position == input.size()) {
      fail(ErrorCode::INVALID, "Truncated PDF value");
    }

    Value result;
    const auto ch = input[position];

    if (ch == '/') {
      result.kind = Kind::NAME;
      result.text = name();
    } else if (input.substr(position).starts_with("<<")) {
      position += 2;
      result.kind = Kind::DICTIONARY;

      while (true) {
        skip();

        if (input.substr(position).starts_with(">>")) {
          position += 2;

          break;
        }

        auto key = name();
        auto value = parse(depth + 1);

        if (!result.dictionary.emplace(std::move(key), std::move(value)).second) {
          fail(ErrorCode::UNSUPPORTED, "Duplicate PDF dictionary keys are unsupported");
        }
      }
    } else if (ch == '[') {
      ++position;
      result.kind = Kind::ARRAY;

      while (true) {
        skip();

        if (position < input.size() && input[position] == ']') {
          ++position;

          break;
        }

        result.array.push_back(parse(depth + 1));
      }
    } else if (ch == '(' || ch == '<') {
      result.kind = Kind::STRING;
      ++position;

      if (ch == '<') {
        int upper = -1;

        while (true) {
          skip();

          if (position == input.size()) {
            fail(ErrorCode::INVALID, "Truncated PDF hex string");
          }

          if (input[position] == '>') {
            ++position;

            break;
          }

          budget.charge();
          const auto digit = hex(input[position++]);

          if (digit < 0) {
            fail(ErrorCode::INVALID, "Invalid PDF hex string");
          }

          if (upper < 0) {
            upper = digit;
          } else {
            budget.append(result.text, static_cast<char>(upper * 16 + digit));
            upper = -1;
          }
        }

        if (upper >= 0) {
          budget.append(result.text, static_cast<char>(upper * 16));
        }
      } else {
        std::size_t nesting = 1;

        while (nesting != 0) {
          budget.charge();

          if (position == input.size()) {
            fail(ErrorCode::INVALID, "Truncated PDF literal string");
          }

          auto next = input[position++];

          if (next == '\\') {
            if (position == input.size()) {
              fail(ErrorCode::INVALID, "Truncated PDF string escape");
            }

            next = input[position++];

            if (next == '\r' || next == '\n') {
              if (next == '\r' && position < input.size() && input[position] == '\n') {
                ++position;
              }

              continue;
            }

            if (next >= '0' && next <= '7') {
              unsigned octal = static_cast<unsigned>(next - '0');

              for (unsigned index = 1;
                   index < 3 && position < input.size() && input[position] >= '0' && input[position] <= '7'; ++index) {
                octal = octal * 8 + static_cast<unsigned>(input[position++] - '0');
              }

              next = static_cast<char>(octal & 255);
            } else {
              switch (next) {
              case 'n':
                next = '\n';
                break;
              case 'r':
                next = '\r';
                break;
              case 't':
                next = '\t';
                break;
              case 'b':
                next = '\b';
                break;
              case 'f':
                next = '\f';
                break;
              default:
                break;
              }
            }
          } else if (next == '(') {
            if (++nesting > budget.limits.maxDepth) {
              fail(ErrorCode::LIMIT, "PDF string nesting limit exceeded");
            }
          } else if (next == ')') {
            if (--nesting == 0) {
              break;
            }
          } else if (next == '\r') {
            next = '\n';

            if (position < input.size() && input[position] == '\n') {
              ++position;
            }
          }

          budget.append(result.text, next);
        }
      }
    } else {
      const auto token = word();

      if (token == "true" || token == "false") {
        result.kind = Kind::BOOLEAN;
        result.number = token == "true" ? 1 : 0;
      } else if (token != "null") {
        auto numberToken = token;

        if (numberToken.starts_with('+')) {
          numberToken.remove_prefix(1);
        }

        const auto [end, error] =
          std::from_chars(numberToken.data(), numberToken.data() + numberToken.size(), result.number);

        if (error != std::errc{} || end != numberToken.data() + numberToken.size() || !std::isfinite(result.number) ||
            token.find_first_of("eE") != std::string_view::npos) {
          fail(ErrorCode::INVALID, "Invalid PDF number");
        }

        result.kind = Kind::NUMBER;
        const auto afterNumber = position;

        if (token.find_first_not_of("0123456789") == std::string_view::npos) {
          skip();

          if (position < input.size() && input[position] >= '0' && input[position] <= '9') {
            // The following token can be the next real coordinate in an array.
            // Commit the lookahead only after seeing an integer generation and R.
            const auto candidate = word();
            std::size_t generation{};
            const auto last = candidate.data() + candidate.size();
            const auto parsedGeneration = std::from_chars(candidate.data(), last, generation);

            if (parsedGeneration.ec == std::errc{} && parsedGeneration.ptr == last && take("R")) {
              std::size_t object{};
              const auto parsed = std::from_chars(token.data(), token.data() + token.size(), object);

              if (parsed.ec != std::errc{}) {
                fail(ErrorCode::INVALID, "PDF reference index overflow");
              }

              result.kind = Kind::REFERENCE;
              result.ref = {object, generation};
            } else {
              position = afterNumber;
            }
          } else {
            position = afterNumber;
          }
        }
      }
    }

    return result;
  }
};

using Dictionary = std::map<std::string, Value, std::less<>>;

const Value *optional(const Dictionary &dictionary, std::string_view key) {
  const auto found = dictionary.find(key);

  return found == dictionary.end() ? nullptr : &found->second;
}

const Value &required(const Dictionary &dictionary, std::string_view key) {
  if (const auto *value = optional(dictionary, key)) {
    return *value;
  }

  fail(ErrorCode::INVALID, "Missing PDF key " + std::string(key));
}

void keys(const Dictionary &dictionary, std::initializer_list<std::string_view> allowed) {
  for (const auto &[key, value] : dictionary) {
    (void)value;

    if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF property " + key);
    }
  }
}

std::size_t positive(const Value &value) {
  if (value.kind != Kind::NUMBER || value.number < 1 || value.number > 2147483647 ||
      std::floor(value.number) != value.number) {
    fail(ErrorCode::INVALID, "Expected positive bounded PDF integer");
  }

  return static_cast<std::size_t>(value.number);
}

bool named(const Value &value, std::string_view text) {
  return value.kind == Kind::NAME && value.text == text;
}

struct Object {
  Value value;
  std::size_t streamOffset{};
  std::size_t streamLength{};
  bool stream{};
};

struct Entry {
  std::size_t offset{};
  std::size_t generation{};
  bool active{};
};

struct Scan {
  PageInfo info;
  std::size_t width{};
  std::size_t height{};
  unsigned components{};
  std::size_t offset{};
  std::size_t length{};
  std::optional<ImageEncoding> encoding;
};

std::size_t byteCount(std::size_t width, std::size_t height, std::size_t channels, std::size_t limit) {
  if (width == 0 || height == 0 || width > limit / channels || height > limit / channels / width) {
    fail(ErrorCode::LIMIT, "PDF image exceeds the decoded-byte limit");
  }

  return width * height * channels;
}

void utf8(std::string &out, std::uint32_t scalar) {
  if (scalar < 0x80) {
    out += static_cast<char>(scalar);
  } else if (scalar < 0x800) {
    out += static_cast<char>(0xc0 | (scalar >> 6));
    out += static_cast<char>(0x80 | (scalar & 63));
  } else if (scalar < 0x10000) {
    out += static_cast<char>(0xe0 | (scalar >> 12));
    out += static_cast<char>(0x80 | ((scalar >> 6) & 63));
    out += static_cast<char>(0x80 | (scalar & 63));
  } else {
    out += static_cast<char>(0xf0 | (scalar >> 18));
    out += static_cast<char>(0x80 | ((scalar >> 12) & 63));
    out += static_cast<char>(0x80 | ((scalar >> 6) & 63));
    out += static_cast<char>(0x80 | (scalar & 63));
  }
}

void metadataScalar(std::string &out, std::uint32_t scalar, bool &pendingSpace) {
  if (scalar <= 0x20 || (scalar >= 0x7f && scalar <= 0x9f)) {
    pendingSpace = !out.empty();

    return;
  }

  if (pendingSpace) {
    out += ' ';
    pendingSpace = false;
  }

  utf8(out, scalar);
}

std::string titleText(const Value &value, Budget &budget) {
  if (value.kind != Kind::STRING) {
    fail(ErrorCode::INVALID, "PDF Title must be a string");
  }

  const auto &text = value.text;

  // UTF-16BE expands to at most three UTF-8 bytes per two source bytes.
  // The token was already charged at four units per byte, so this product fits.
  budget.allocate(text.size() * 4);

  if (text.starts_with("\xfe\xff")) {
    if (text.size() % 2 != 0) {
      fail(ErrorCode::INVALID, "Truncated UTF-16 PDF Title");
    }

    std::string result;
    bool pendingSpace{};

    for (std::size_t index = 2; index < text.size(); index += 2) {
      auto unit = [&text](std::size_t at) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(text[at])) * 256 +
               static_cast<unsigned char>(text[at + 1]);
      };

      auto code = unit(index);

      if (code == 0) {
        break;
      }

      if (code >= 0xd800 && code <= 0xdbff) {
        if (text.size() - index < 4) {
          fail(ErrorCode::INVALID, "Truncated PDF Title surrogate");
        }

        const auto low = unit(index + 2);

        if (low < 0xdc00 || low > 0xdfff) {
          fail(ErrorCode::INVALID, "Invalid PDF Title surrogate");
        }

        code = 0x10000 + (code - 0xd800) * 1024 + low - 0xdc00;
        index += 2;
      } else if (code >= 0xdc00 && code <= 0xdfff) {
        fail(ErrorCode::INVALID, "Invalid PDF Title surrogate");
      }

      metadataScalar(result, code, pendingSpace);
    }

    return result;
  }

  if (std::any_of(text.begin(), text.end(), [](unsigned char ch) {
        return ch >= 128;
      })) {
    fail(ErrorCode::UNSUPPORTED, "Non-ASCII PDFDocEncoding Title requires a compatible PDF engine");
  }

  std::string result;
  bool pendingSpace{};

  for (const auto ch : text) {
    if (ch == 0) {
      break;
    }

    metadataScalar(result, static_cast<unsigned char>(ch), pendingSpace);
  }

  return result;
}
} // namespace

namespace {
struct Parsed {
  Limits limits;
  std::vector<std::uint8_t> bytes;
  std::vector<Scan> scans;
  std::vector<PageInfo> pages;
  std::string title;
};

class Parser {
public:
  Parser(std::vector<std::uint8_t> bytes, Limits limits, std::stop_token stop)
      : data{limits, std::move(bytes), {}, {}, {}}, budget{limits, stop},
        source(reinterpret_cast<const char *>(data.bytes.data()), data.bytes.size()) {
  }

  Parsed run() {
    const bool versionOne = source.size() >= 9 && source.starts_with("%PDF-1.") && source[7] >= '0' && source[7] <= '7';
    const bool versionTwo = source.size() >= 9 && source.starts_with("%PDF-2.0");

    if ((!versionOne && !versionTwo) || !space(static_cast<unsigned char>(source[8]))) {
      fail(ErrorCode::INVALID, "Missing or invalid PDF header");
    }

    auto tail = source.size();

    while (tail != 0 && space(static_cast<unsigned char>(source[tail - 1]))) {
      --tail;
    }

    if (tail < 5 || source.substr(tail - 5, 5) != "%%EOF") {
      fail(ErrorCode::INVALID, "Missing PDF EOF marker");
    }

    const auto start = source.rfind("startxref", tail - 5);

    if (start == std::string_view::npos) {
      fail(ErrorCode::INVALID, "Missing PDF xref locator");
    }

    Lexer locator(source.substr(0, tail - 5), budget, start + 9);
    xrefOffset = locator.integer();
    locator.skip();

    if (locator.position != tail - 5 || xrefOffset >= start) {
      fail(ErrorCode::INVALID, "Invalid PDF xref locator");
    }

    Lexer xref(source, budget, xrefOffset);

    if (!xref.take("xref")) {
      fail(ErrorCode::UNSUPPORTED, "PDF xref streams require a compatible PDF engine");
    }

    while (!xref.take("trailer")) {
      const auto first = xref.integer();
      const auto count = xref.integer();

      if (first > data.limits.maxObjects || count > data.limits.maxObjects - first) {
        fail(ErrorCode::LIMIT, "PDF xref object limit exceeded");
      }

      for (std::size_t index = 0; index < count; ++index) {
        const auto offset = xref.integer();
        const auto generation = xref.integer();
        const auto state = xref.word();

        if (state != "n" && state != "f") {
          fail(ErrorCode::INVALID, "Invalid PDF xref entry");
        }

        if (generation > 65535 || (state == "n" && (offset == 0 || offset >= xrefOffset))) {
          fail(ErrorCode::INVALID, "Invalid PDF xref offset or generation");
        }

        budget.allocate(sizeof(Entry) + 128);

        if (!entries.emplace(first + index, Entry{offset, generation, state == "n"}).second) {
          fail(ErrorCode::UNSUPPORTED, "Overlapping PDF xref sections require a compatible engine");
        }
      }
    }

    auto trailer = xref.parse();

    if (trailer.kind != Kind::DICTIONARY) {
      fail(ErrorCode::INVALID, "Missing PDF trailer dictionary");
    }

    keys(trailer.dictionary, {"Size", "Root", "Info", "ID"});

    const auto count = positive(required(trailer.dictionary, "Size"));

    if (count > data.limits.maxObjects || entries.empty() || entries.rbegin()->first >= count || !entries.contains(0) ||
        entries.at(0).active) {
      fail(ErrorCode::INVALID, "Inconsistent PDF xref size");
    }

    xref.skip();

    if (xref.position != start) {
      fail(ErrorCode::UNSUPPORTED, "Additional PDF revision data requires a compatible engine");
    }

    for (const auto &[index, entry] : entries) {
      if (entry.active) {
        object(Ref{index, entry.generation});
      }
    }

    std::sort(ranges.begin(), ranges.end());

    for (std::size_t index = 1; index < ranges.size(); ++index) {
      if (ranges[index].first < ranges[index - 1].second) {
        fail(ErrorCode::INVALID, "Overlapping PDF object byte ranges");
      }
    }

    const auto &root = dictionary(required(trailer.dictionary, "Root"));
    keys(root, {"Type", "Pages", "Version"});

    if (!named(required(root, "Type"), "Catalog")) {
      fail(ErrorCode::INVALID, "Missing PDF catalog type");
    }

    if (const auto *info = optional(trailer.dictionary, "Info")) {
      const auto &values = dictionary(*info);
      keys(values,
           {"Title", "Author", "Subject", "Keywords", "Creator", "Producer", "CreationDate", "ModDate", "Trapped"});

      if (const auto *title = optional(values, "Title")) {
        data.title = titleText(resolve(*title), budget);
      }
    }

    Inherited inherited;
    visit(required(root, "Pages"), inherited, {}, 0);

    if (data.pages.empty()) {
      fail(ErrorCode::UNSUPPORTED, "PDF contains no supported scan pages");
    }

    return std::move(data);
  }

private:
  struct Inherited {
    std::optional<std::array<double, 4>> media;
    std::optional<std::array<double, 4>> crop;
    const Value *resources{};
    unsigned rotation{};
  };

  Parsed data;
  Budget budget;
  std::string_view source;
  std::size_t xrefOffset{};
  std::map<std::size_t, Entry> entries;
  std::map<std::size_t, Object> objects;
  std::vector<std::pair<std::size_t, std::size_t>> ranges;
  std::set<Ref> visited;

  const Object &object(Ref reference) {
    budget.charge();
    const auto found = entries.find(reference.object);

    if (found == entries.end() || !found->second.active || found->second.generation != reference.generation) {
      fail(ErrorCode::INVALID, "Missing PDF indirect object");
    }

    if (const auto parsed = objects.find(reference.object); parsed != objects.end()) {
      return parsed->second;
    }

    Lexer lexer(source.substr(0, xrefOffset), budget, found->second.offset);

    if (lexer.integer() != reference.object || lexer.integer() != reference.generation || !lexer.take("obj")) {
      fail(ErrorCode::INVALID, "PDF xref does not point to the named object");
    }

    Object parsed;
    parsed.value = lexer.parse();
    lexer.skip();

    if (lexer.take("stream")) {
      if (parsed.value.kind != Kind::DICTIONARY) {
        fail(ErrorCode::INVALID, "PDF stream is missing its dictionary");
      }

      const auto &length = required(parsed.value.dictionary, "Length");

      if (length.kind == Kind::REFERENCE) {
        fail(ErrorCode::UNSUPPORTED, "Indirect PDF stream lengths require a compatible engine");
      }

      if (length.kind != Kind::NUMBER || length.number < 0 || length.number > static_cast<double>(source.size()) ||
          std::floor(length.number) != length.number) {
        fail(ErrorCode::INVALID, "Invalid PDF stream length");
      }

      if (lexer.position < source.size() && source[lexer.position] == '\r') {
        ++lexer.position;

        if (lexer.position < source.size() && source[lexer.position] == '\n') {
          ++lexer.position;
        }
      } else if (lexer.position < source.size() && source[lexer.position] == '\n') {
        ++lexer.position;
      } else {
        fail(ErrorCode::INVALID, "Missing PDF stream line ending");
      }

      parsed.stream = true;
      parsed.streamOffset = lexer.position;
      parsed.streamLength = static_cast<std::size_t>(length.number);

      if (lexer.position > xrefOffset || parsed.streamLength > xrefOffset - lexer.position) {
        fail(ErrorCode::INVALID, "PDF stream extends past its source");
      }

      lexer.position += parsed.streamLength;

      if (!lexer.take("endstream")) {
        fail(ErrorCode::INVALID, "Missing PDF stream terminator");
      }
    }

    if (!lexer.take("endobj")) {
      fail(ErrorCode::INVALID, "Missing PDF object terminator");
    }

    budget.allocate(sizeof(Object) + 128);
    ranges.emplace_back(found->second.offset, lexer.position);

    return objects.emplace(reference.object, std::move(parsed)).first->second;
  }

  const Value &resolve(const Value &value) {
    auto *resolved = &value;

    for (std::size_t depth = 0; resolved->kind == Kind::REFERENCE; ++depth) {
      if (depth >= data.limits.maxDepth) {
        fail(ErrorCode::LIMIT, "PDF reference depth exceeded");
      }

      const auto &indirect = object(resolved->ref);

      if (indirect.stream) {
        fail(ErrorCode::INVALID, "PDF stream used as a plain value");
      }

      resolved = &indirect.value;
    }

    return *resolved;
  }

  const Dictionary &dictionary(const Value &value) {
    const auto &resolved = resolve(value);

    if (resolved.kind != Kind::DICTIONARY) {
      fail(ErrorCode::INVALID, "Expected PDF dictionary");
    }

    return resolved.dictionary;
  }

  std::array<double, 4> box(const Value &value) {
    const auto &resolved = resolve(value);

    if (resolved.kind != Kind::ARRAY || resolved.array.size() != 4) {
      fail(ErrorCode::INVALID, "Invalid PDF page box");
    }

    std::array<double, 4> result;

    for (std::size_t index = 0; index < 4; ++index) {
      const auto &number = resolve(resolved.array[index]);

      if (number.kind != Kind::NUMBER) {
        fail(ErrorCode::INVALID, "Invalid PDF page box coordinate");
      }

      result[index] = number.number;
    }

    if (result[0] != 0 || result[1] != 0 || result[2] <= 0 || result[3] <= 0) {
      fail(ErrorCode::UNSUPPORTED, "Offset or empty PDF page boxes require a compatible engine");
    }

    return result;
  }

  const Object &stream(const Value &value) {
    if (value.kind != Kind::REFERENCE) {
      fail(ErrorCode::UNSUPPORTED, "Direct PDF content streams require a compatible engine");
    }

    const auto &result = object(value.ref);

    if (!result.stream) {
      fail(ErrorCode::INVALID, "Expected PDF stream object");
    }

    return result;
  }

  void visit(const Value &reference, Inherited inherited, std::optional<Ref> parent, std::size_t depth) {
    budget.charge();

    if (depth >= data.limits.maxDepth) {
      fail(ErrorCode::LIMIT, "PDF page tree depth exceeded");
    }

    if (reference.kind != Kind::REFERENCE || !visited.insert(reference.ref).second) {
      fail(ErrorCode::INVALID, "PDF page tree has duplicate or cyclic entries");
    }

    const auto &node = dictionary(reference);
    const auto &type = required(node, "Type");

    if (!named(type, "Pages") && !named(type, "Page")) {
      fail(ErrorCode::INVALID, "Invalid PDF page tree type");
    }

    keys(node, named(type, "Pages")
                 ? std::initializer_list<std::string_view>{"Type", "Parent", "Kids", "Count", "MediaBox", "CropBox",
                                                           "Rotate", "Resources"}
                 : std::initializer_list<std::string_view>{"Type", "Parent", "MediaBox", "CropBox", "Rotate",
                                                           "Resources", "Contents"});

    const auto *actualParent = optional(node, "Parent");

    if ((parent && (!actualParent || actualParent->kind != Kind::REFERENCE || actualParent->ref != *parent)) ||
        (!parent && actualParent)) {
      fail(ErrorCode::INVALID, "Inconsistent PDF page parent");
    }

    if (const auto *media = optional(node, "MediaBox")) {
      inherited.media = box(*media);
    }

    if (const auto *crop = optional(node, "CropBox")) {
      inherited.crop = box(*crop);
    }

    if (const auto *rotation = optional(node, "Rotate")) {
      const auto &value = resolve(*rotation);

      if (value.kind != Kind::NUMBER || value.number < -36000 || value.number > 36000 ||
          std::floor(value.number) != value.number || std::fmod(value.number, 90) != 0) {
        fail(ErrorCode::INVALID, "Invalid PDF page rotation");
      }

      inherited.rotation = static_cast<unsigned>((static_cast<int>(value.number) % 360 + 360) % 360);
    }

    if (const auto *resources = optional(node, "Resources")) {
      inherited.resources = resources;
    }

    if (named(type, "Pages")) {
      const auto &kids = resolve(required(node, "Kids"));

      if (kids.kind != Kind::ARRAY) {
        fail(ErrorCode::INVALID, "Invalid PDF page children");
      }

      const auto before = data.pages.size();

      for (const auto &child : kids.array) {
        visit(child, inherited, reference.ref, depth + 1);
      }

      if (positive(resolve(required(node, "Count"))) != data.pages.size() - before) {
        fail(ErrorCode::INVALID, "Inconsistent PDF page count");
      }

      return;
    }

    if (!inherited.media || !inherited.resources || (inherited.crop && *inherited.crop != *inherited.media)) {
      fail(ErrorCode::UNSUPPORTED, "Missing or cropped PDF scan geometry requires a compatible engine");
    }

    if (data.pages.size() >= data.limits.maxPages) {
      fail(ErrorCode::LIMIT, "PDF page count limit exceeded");
    }

    auto scan = scanPage(node, inherited);
    data.pages.push_back(scan.info);
    data.scans.push_back(std::move(scan));
  }

  Scan scanPage(const Dictionary &node, const Inherited &inherited) {
    auto contentValue = &required(node, "Contents");

    if (contentValue->kind == Kind::ARRAY) {
      if (contentValue->array.size() != 1) {
        fail(ErrorCode::UNSUPPORTED, "Multiple PDF content streams require a compatible engine");
      }

      contentValue = &contentValue->array.front();
    }

    const auto &content = stream(*contentValue);
    keys(content.value.dictionary, {"Length"});

    Lexer commands(source.substr(content.streamOffset, content.streamLength), budget);

    if (!commands.take("q")) {
      fail(ErrorCode::UNSUPPORTED, "PDF page is outside the simple scan profile");
    }

    std::array<double, 6> matrix;

    for (auto &value : matrix) {
      commands.skip();

      if (commands.position == commands.input.size() ||
          commands.input.find_first_of("0123456789+-.", commands.position) != commands.position) {
        fail(ErrorCode::UNSUPPORTED, "PDF content requires a general graphics interpreter");
      }

      const auto token = commands.parse();

      if (token.kind != Kind::NUMBER) {
        fail(ErrorCode::UNSUPPORTED, "PDF scan matrix must be numeric");
      }

      value = token.number;
    }

    if (!commands.take("cm")) {
      fail(ErrorCode::UNSUPPORTED, "PDF scan requires one image matrix");
    }

    commands.skip();

    if (commands.position == commands.input.size() || commands.input[commands.position] != '/') {
      fail(ErrorCode::UNSUPPORTED, "PDF content requires a general graphics interpreter");
    }

    const auto imageName = commands.name();

    if (!commands.take("Do") || !commands.take("Q")) {
      fail(ErrorCode::UNSUPPORTED, "PDF page has unsupported graphics commands");
    }

    commands.skip();

    if (commands.position != commands.input.size()) {
      fail(ErrorCode::UNSUPPORTED, "PDF page has additional graphics commands");
    }

    const auto width = (*inherited.media)[2];
    const auto height = (*inherited.media)[3];

    if (matrix != std::array<double, 6>{width, 0, 0, height, 0, 0}) {
      fail(ErrorCode::UNSUPPORTED, "PDF scan must cover its complete MediaBox");
    }

    const auto &resources = dictionary(*inherited.resources);
    keys(resources, {"XObject"});

    const auto &images = dictionary(required(resources, "XObject"));

    if (images.size() != 1 || !images.contains(imageName)) {
      fail(ErrorCode::UNSUPPORTED, "PDF scan must have exactly one named image resource");
    }

    const auto &image = stream(required(images, imageName));
    const auto &values = image.value.dictionary;
    keys(values,
         {"Type", "Subtype", "Width", "Height", "ColorSpace", "BitsPerComponent", "Length", "Filter", "Interpolate"});

    if (!named(required(values, "Type"), "XObject") || !named(required(values, "Subtype"), "Image")) {
      fail(ErrorCode::UNSUPPORTED, "PDF XObject is outside the image scan profile");
    }

    if (const auto *interpolate = optional(values, "Interpolate")) {
      if (interpolate->kind != Kind::BOOLEAN || interpolate->number != 0) {
        fail(ErrorCode::UNSUPPORTED, "Interpolated PDF images require a compatible engine");
      }
    }

    Scan scan;
    scan.info = {width, height, inherited.rotation};
    scan.width = positive(resolve(required(values, "Width")));
    scan.height = positive(resolve(required(values, "Height")));
    scan.offset = image.streamOffset;
    scan.length = image.streamLength;

    if (positive(resolve(required(values, "BitsPerComponent"))) != 8) {
      fail(ErrorCode::UNSUPPORTED, "Only 8-bit PDF scans are supported");
    }

    const auto &color = resolve(required(values, "ColorSpace"));

    if (named(color, "DeviceRGB")) {
      scan.components = 3;
    } else if (named(color, "DeviceGray")) {
      scan.components = 1;
    } else {
      fail(ErrorCode::UNSUPPORTED, "PDF scan color space requires a compatible engine");
    }

    const auto bytes = byteCount(scan.width, scan.height, scan.components, data.limits.maxDecodedBytes);

    if (const auto *filter = optional(values, "Filter")) {
      if (named(*filter, "DCTDecode")) {
        scan.encoding = ImageEncoding::JPEG;
      } else if (named(*filter, "FlateDecode")) {
        scan.encoding = ImageEncoding::FLATE;
      } else {
        fail(ErrorCode::UNSUPPORTED, "PDF scan filter requires a compatible engine");
      }
    } else if (scan.length != bytes) {
      fail(ErrorCode::INVALID, "PDF image samples do not match its dimensions");
    }

    return scan;
  }
};
} // namespace

struct Document::Impl : Parsed {
  explicit Impl(Parsed parsed) : Parsed(std::move(parsed)) {
  }
};

Error::Error(ErrorCode code, std::string message) : std::runtime_error(std::move(message)), code_(code) {
}

ErrorCode Error::code() const noexcept {
  return code_;
}

Document::Document(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {
}

Document Document::open(std::vector<std::uint8_t> bytes, Limits limits, std::stop_token stop) {
  cancelled(stop);

  if (limits.maxFileBytes == 0 || limits.maxObjects == 0 || limits.maxPages == 0 || limits.maxDepth == 0 ||
      limits.maxSyntaxBytes == 0 || limits.maxWorkUnits == 0 || limits.maxDecodedBytes == 0) {
    fail(ErrorCode::LIMIT, "PDF limits must be positive");
  }

  constexpr std::size_t MAX_SUPPORTED_DEPTH = 256;

  if (limits.maxDepth > MAX_SUPPORTED_DEPTH) {
    fail(ErrorCode::LIMIT, "PDF syntax depth exceeds the implementation ceiling");
  }

  if (bytes.size() > limits.maxFileBytes) {
    fail(ErrorCode::LIMIT, "PDF source exceeds its byte limit");
  }

  return Document(std::make_shared<const Impl>(Parser(std::move(bytes), limits, stop).run()));
}

std::span<const PageInfo> Document::pages() const noexcept {
  return impl_->pages;
}

const std::string &Document::title() const noexcept {
  return impl_->title;
}

Image Document::renderPage(std::size_t index, std::size_t width, std::size_t height, const DecodeImage &decode,
                           const AdmitPixels &admit, std::stop_token stop) const {
  // Retain the immutable source even if a reentrant callback replaces its caller's document.
  const auto owner = impl_;
  cancelled(stop);

  if (index >= owner->scans.size()) {
    fail(ErrorCode::INVALID, "PDF page index is outside the document");
  }

  if (width > 2147483647 || height > 2147483647) {
    fail(ErrorCode::LIMIT, "PDF output dimensions exceed the implementation ceiling");
  }

  const auto &scan = owner->scans[index];
  const auto bytes = byteCount(width, height, 3, owner->limits.maxDecodedBytes);
  const auto sourceBytes = byteCount(scan.width, scan.height, scan.components, owner->limits.maxDecodedBytes);

  if (width > owner->limits.maxWorkUnits || height > owner->limits.maxWorkUnits / width) {
    fail(ErrorCode::LIMIT, "PDF raster work limit exceeded");
  }

  if (scan.encoding && !decode) {
    fail(ErrorCode::UNSUPPORTED, "PDF image requires an explicit decoder");
  }

  if (admit) {
    admit(bytes);
  }

  cancelled(stop);
  auto samples = std::span<const std::uint8_t>(owner->bytes).subspan(scan.offset, scan.length);
  std::vector<std::uint8_t> decoded;

  if (scan.encoding) {
    decoded = decode(samples, *scan.encoding, scan.width, scan.height, scan.components, stop);
    cancelled(stop);

    if (decoded.size() != sourceBytes) {
      fail(ErrorCode::INVALID, "PDF image decoder returned an unexpected sample count");
    }

    samples = decoded;
  }

  cancelled(stop);
  Image output{width, height, std::vector<std::uint8_t>(bytes)};
  const auto scaled = [](std::size_t value, std::size_t dimension, std::size_t extent) {
    // Map the destination pixel center into source space. Both dimensions are
    // bounded by INT32_MAX, so the doubled product fits in uint64_t.
    const auto center = 2 * static_cast<std::uint64_t>(value) + 1;

    return static_cast<std::size_t>(center * dimension / (2 * static_cast<std::uint64_t>(extent)));
  };

  for (std::size_t y = 0; y < height; ++y) {
    cancelled(stop);

    for (std::size_t x = 0; x < width; ++x) {
      auto sx = scaled(x, scan.width, width);
      auto sy = scaled(y, scan.height, height);

      switch (scan.info.rotation) {
      case 90:
        sx = scaled(y, scan.width, height);
        sy = scan.height - 1 - scaled(x, scan.height, width);
        break;
      case 180:
        sx = scan.width - 1 - sx;
        sy = scan.height - 1 - sy;
        break;
      case 270:
        sx = scan.width - 1 - scaled(y, scan.width, height);
        sy = scaled(x, scan.height, width);
        break;
      default:
        break;
      }

      const auto from = (sy * scan.width + sx) * scan.components;
      const auto to = (y * width + x) * 3;

      for (unsigned channel = 0; channel < 3; ++channel) {
        output.pixels[to + channel] = samples[from + (scan.components == 1 ? 0 : channel)];
      }
    }
  }

  return output;
}
} // namespace reader_pdf
