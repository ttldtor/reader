// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "content.hpp"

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

namespace reader_pdf::detail {
[[noreturn]] inline void fail(ErrorCode code, std::string message) {
  throw Error(code, std::move(message));
}

inline void cancelled(std::stop_token stop) {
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

inline bool space(unsigned char ch) {
  return ch == 0 || ch == 9 || ch == 10 || ch == 12 || ch == 13 || ch == 32;
}

inline bool delimiter(unsigned char ch) {
  return space(ch) || ch == '(' || ch == ')' || ch == '<' || ch == '>' || ch == '[' || ch == ']' || ch == '{' ||
         ch == '}' || ch == '/' || ch == '%';
}

inline int hex(char ch) {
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

  static double number(std::string_view token) {
    double value{};
    auto numberToken = token;

    if (numberToken.starts_with('+')) {
      numberToken.remove_prefix(1);
    }

    const auto [end, error] =
      std::from_chars(numberToken.data(), numberToken.data() + numberToken.size(), value);

    if (error != std::errc{} || end != numberToken.data() + numberToken.size() || !std::isfinite(value) ||
        token.find_first_of("eE") != std::string_view::npos) {
      fail(ErrorCode::INVALID, "Invalid PDF number");
    }

    return value;
  }

  Value parse(std::size_t depth = 0, bool references = true) {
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
        auto value = parse(depth + 1, references);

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

        result.array.push_back(parse(depth + 1, references));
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
        result.number = number(token);
        result.kind = Kind::NUMBER;
        const auto afterNumber = position;

        if (references && token.find_first_not_of("0123456789") == std::string_view::npos) {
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

inline const Value *optional(const Dictionary &dictionary, std::string_view key) {
  const auto found = dictionary.find(key);

  return found == dictionary.end() ? nullptr : &found->second;
}

inline const Value &required(const Dictionary &dictionary, std::string_view key) {
  if (const auto *value = optional(dictionary, key)) {
    return *value;
  }

  fail(ErrorCode::INVALID, "Missing PDF key " + std::string(key));
}

inline void keys(const Dictionary &dictionary, std::initializer_list<std::string_view> allowed) {
  for (const auto &[key, value] : dictionary) {
    (void)value;

    if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF property " + key);
    }
  }
}

inline std::size_t positive(const Value &value) {
  if (value.kind != Kind::NUMBER || value.number < 1 || value.number > 2147483647 ||
      std::floor(value.number) != value.number) {
    fail(ErrorCode::INVALID, "Expected positive bounded PDF integer");
  }

  return static_cast<std::size_t>(value.number);
}

inline bool named(const Value &value, std::string_view text) {
  return value.kind == Kind::NAME && value.text == text;
}

struct Object {
  Value value;
  std::size_t streamOffset{};
  std::size_t streamLength{};
  bool stream{};
};

struct FaxOptions {
  int k{-1};
  bool endOfLine{};
  bool byteAlign{};
  bool endOfBlock{true};
  bool blackIs1{};
};

struct Scan {
  std::size_t width{};
  std::size_t height{};
  unsigned components{};
  std::size_t offset{};
  std::size_t length{};
  std::optional<ImageEncoding> encoding;
  std::shared_ptr<const std::vector<Color>> palette;
  bool indexed{};
  bool interpolate{};
  bool stencil{};
  bool packedFlate{};
  bool fax{};
  FaxOptions faxOptions;
  bool jbig2{};
  std::shared_ptr<const std::vector<std::uint8_t>> jbig2Globals;
  std::shared_ptr<const Scan> alpha;
  std::shared_ptr<const std::vector<std::uint8_t>> samples;
  std::shared_ptr<const std::vector<std::uint8_t>> encoded;
  std::array<double, 8> decode{0, 1, 0, 1, 0, 1, 0, 1};
};

inline std::size_t byteCount(std::size_t width, std::size_t height, std::size_t channels, std::size_t limit) {
  if (width == 0 || height == 0 || width > limit / channels || height > limit / channels / width) {
    fail(ErrorCode::LIMIT, "PDF image exceeds the decoded-byte limit");
  }

  return width * height * channels;
}

inline void utf8(std::string &out, std::uint32_t scalar) {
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

struct Page {
  Box crop;
  Scene scene;
  std::vector<Scan> images;
  std::string text;
};

// All references are borrowed during compilation only. Parser objects live in
// stable nodes and are discarded before the immutable document is published.
struct Resources {
  Budget &budget;
  const Inflate &inflate;
  std::span<const std::uint8_t> bytes;
  std::function<const Value &(const Value &)> resolve;
  std::function<const Object &(const Value &)> stream;

  const Dictionary &dictionary(const Value &value) const {
    const auto &v = resolve(value);
    if (v.kind != Kind::DICTIONARY) {
      fail(ErrorCode::INVALID, "Expected PDF resource dictionary");
    }
    return v.dictionary;
  }

  std::vector<std::uint8_t> read(const Object &object) const;
};

struct Entry {
  std::size_t offset{}; // Byte offset or containing object stream ID.
  std::size_t generation{};
  bool active{};
  bool packed{};
  std::size_t slot{};
};

void readXref(const Resources &r, Object &object, std::size_t offset, std::map<std::size_t, Entry> &entries);

// The owning decoded stream and directory outlive every borrowed slice used
// while resolving its members. Only the requested member becomes a Value.
struct PackedStream {
  std::vector<std::uint8_t> bytes;
  std::vector<std::pair<std::size_t, std::size_t>> index;
};

PackedStream readPackedStream(const Resources &r, const Object &container);
void unpackObjectStream(const Resources &r, std::size_t containerId, const std::map<std::size_t, Entry> &entries,
                        std::map<std::size_t, Object> &objects, const PackedStream &stream, std::size_t targetId);

using Face = std::function<Letter(std::string_view)>;
using FontCache = std::map<const Dictionary *, Face>;
Face loadFace(const Resources &resources, const Dictionary &font);
Page compilePage(const Resources &resources, const Value *contents, const Dictionary &local, Box crop,
                 FontCache &fonts);
Image render(const Page &page, unsigned rotation, std::span<const std::uint8_t> source, std::size_t width,
             std::size_t height, const Limits &limits, const DecodeImage &decode, const AdmitPixels &admit,
             std::stop_token stop);
} // namespace reader_pdf::detail
