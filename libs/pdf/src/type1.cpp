// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "type1.hpp"
#include "cff_names.hpp"
#include <charconv>
#include <limits>
#include <set>

namespace reader_pdf::detail {
namespace {
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t MAX_PROGRAM_BYTES = 32 * 1024 * 1024;
constexpr std::size_t MAX_DICTIONARY_ITEMS = 65536;
constexpr unsigned MAX_SUBR_DEPTH = 10;
constexpr unsigned MAX_COMPOSITION_DEPTH = 8;
constexpr std::size_t MAX_OUTLINE_POINTS = 262144;

[[noreturn]] void invalid(const char *text) {
  throw Error(ErrorCode::INVALID, text);
}

[[noreturn]] void unsupported(const char *text) {
  throw Error(ErrorCode::UNSUPPORTED, text);
}

void account(const Charge &charge, std::size_t work, std::size_t storage = 0) {
  if (charge) {
    charge(work, storage);
  }
}

bool white(unsigned char c) {
  return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}

bool delimiter(unsigned char c) {
  return white(c) || c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' ||
         c == '/' || c == '%';
}

class Tokens {
  std::span<const std::uint8_t> source_;
  const Charge &charge_;
  std::size_t at_{};

public:
  Tokens(std::span<const std::uint8_t> source, const Charge &charge) : source_(source), charge_(charge) {
  }

  std::string_view next() {
    for (;;) {
      account(charge_, 1);
      while (at_ < source_.size() && white(source_[at_])) {
        ++at_;
      }

      if (at_ == source_.size()) {
        return {};
      }

      if (source_[at_] != '%') {
        break;
      }

      while (at_ < source_.size() && source_[at_] != 10 && source_[at_] != 13) {
        ++at_;
      }
    }

    const auto start = at_++;
    const auto c = source_[start];

    if (c == '(') {
      unsigned depth = 1;

      while (at_ < source_.size() && depth) {
        account(charge_, 1);
        const auto ch = source_[at_++];

        if (ch == '\\' && at_ < source_.size()) {
          ++at_;
        } else if (ch == '(') {
          if (++depth > 64) {
            throw Error(ErrorCode::LIMIT, "Type 1 string nesting limit exceeded");
          }
        } else if (ch == ')') {
          --depth;
        }
      }

      if (depth) {
        invalid("Unterminated Type 1 string");
      }

      return view(start);
    }

    if (c == '/' || !delimiter(c)) {
      while (at_ < source_.size() && !delimiter(source_[at_])) {
        ++at_;
      }
    }

    return view(start);
  }

  double number() {
    const auto token = next();
    double value{};
    const auto result = std::from_chars(token.data(), token.data() + token.size(), value);

    if (result.ec != std::errc{} || result.ptr != token.data() + token.size() || !std::isfinite(value) ||
        std::abs(value) > 1e9) {
      invalid("Invalid Type 1 dictionary number");
    }

    return value;
  }

  std::size_t integer(std::size_t max = MAX_DICTIONARY_ITEMS) {
    const auto n = number();

    if (n < 0 || n > double(max) || std::floor(n) != n) {
      invalid("Invalid Type 1 dictionary integer");
    }

    return static_cast<std::size_t>(n);
  }

  std::span<const std::uint8_t> binary(std::size_t size) {
    // RD consumes exactly one separating whitespace byte. CRLF counts as one.
    if (at_ == source_.size() || !white(source_[at_])) {
      invalid("Missing Type 1 binary separator");
    }

    const auto first = source_[at_++];

    if (first == 13 && at_ < source_.size() && source_[at_] == 10) {
      ++at_;
    }

    if (size > source_.size() - at_) {
      invalid("Truncated Type 1 binary program");
    }

    const auto result = source_.subspan(at_, size);
    at_ += size;

    return result;
  }

private:
  std::string_view view(std::size_t start) const {
    return {reinterpret_cast<const char *>(source_.data() + start), at_ - start};
  }
};

// Type 1's specified reversible byte representation, with the published
// initial state for eexec or charstrings. No executable PostScript is invoked.
Bytes decode(std::span<const std::uint8_t> input, std::uint16_t initial, std::size_t discard, const Charge &charge) {
  if (input.size() < discard) {
    invalid("Truncated Type 1 byte prefix");
  }

  account(charge, input.size(), input.size() - discard);
  Bytes result;
  result.reserve(input.size() - discard);
  std::uint16_t state = initial;

  for (std::size_t i = 0; i < input.size(); ++i) {
    const auto byte = input[i];
    const auto plain = std::uint8_t(byte ^ (state >> 8));
    state = static_cast<std::uint16_t>((std::uint32_t(byte) + state) * 52845u + 22719u);

    if ((i & 4095u) == 0) {
      account(charge, 0);
    }

    if (i >= discard) {
      result.push_back(plain);
    }
  }

  return result;
}

class Program;

class Outline {
  const Program &font_;
  const Charge &charge_;
  Matrix matrix_;
  Glyph glyph_;
  Point point_{};
  std::array<double, 24> stack_{};
  std::size_t size_{}, points_{};
  std::array<double, 24> returned_{};
  std::size_t returnedSize_{}, returnedAt_{};
  std::array<Point, 8> flex_{};
  std::size_t flexSize_{};
  bool flexing_{}, widthSeen_{}, ended_{};
  unsigned compositionDepth_{};

public:
  Outline(const Program &font, const Charge &charge, Matrix matrix, unsigned depth)
      : font_(font), charge_(charge), matrix_(matrix), compositionDepth_(depth) {
  }

  Glyph run(std::span<const std::uint8_t> program);

private:
  void require(std::size_t count) const {
    if (size_ != count) {
      invalid("Incorrect Type 1 operand count");
    }
  }

  void push(double value) {
    if (!std::isfinite(value) || std::abs(value) > 1e9) {
      throw Error(ErrorCode::LIMIT, "Type 1 numeric operand exceeds bounds");
    }

    if (size_ == stack_.size()) {
      invalid("Type 1 operand stack overflow");
    }

    stack_[size_++] = value;
  }

  double pop() {
    if (!size_) {
      invalid("Type 1 operand stack underflow");
    }

    return stack_[--size_];
  }

  void append(Point p);
  void close();
  void move(double dx, double dy);
  void line(double dx, double dy);
  void curve(double ax, double ay, double bx, double by, double cx, double cy);
  void flatten(Point a, Point b, Point c, Point d, unsigned depth);
  void parse(std::span<const std::uint8_t> bytes, unsigned depth);
  bool escaped(unsigned op);
  void other();
  void compose();
};

class Program {
  Matrix matrix_{.001, 0, 0, .001, 0, 0};
  std::map<std::string, Bytes, std::less<>> chars_;
  std::vector<Bytes> subrs_;
  std::array<std::string, 256> encoding_{};
  std::map<unsigned, std::string> names_;
  bool pdfEncoding_{}, winAnsi_{};

public:
  Program(Bytes bytes, std::size_t clearLength, std::size_t encryptedLength, std::map<unsigned, std::string> names,
          bool pdfEncoding, bool winAnsi, const Charge &charge)
      : names_(std::move(names)), pdfEncoding_(pdfEncoding), winAnsi_(winAnsi) {
    if (bytes.size() > MAX_PROGRAM_BYTES || clearLength > bytes.size() ||
        encryptedLength > bytes.size() - clearLength || encryptedLength < 4) {
      invalid("Invalid Type 1 font stream lengths");
    }

    const std::span<const std::uint8_t> source(bytes);
    readHeader(source.first(clearLength), charge);

    auto encoded = source.subspan(clearLength, encryptedLength);
    Bytes binary;
    bool hex = encoded.size() >= 4;

    for (std::size_t i = 0; i < std::min<std::size_t>(4, encoded.size()); ++i) {
      hex = hex && hexValue(encoded[i]) >= 0;
    }

    if (hex) {
      account(charge, encoded.size(), encoded.size() / 2);
      int first = -1;
      binary.reserve(encoded.size() / 2);

      for (const auto c : encoded) {
        if (white(c)) {
          continue;
        }

        const auto value = hexValue(c);

        if (value < 0) {
          invalid("Invalid hexadecimal Type 1 data");
        }

        if (first < 0) {
          first = value;
        } else {
          binary.push_back(std::uint8_t(first * 16 + value));
          first = -1;
        }
      }

      if (first >= 0) {
        invalid("Incomplete hexadecimal Type 1 byte");
      }

      encoded = binary;
    }

    auto plain = decode(encoded, 55665, 4, charge);
    readPrivate(plain, charge);
  }

  Glyph glyph(std::uint32_t code, const Charge &charge) const {
    if (code > 255) {
      unsupported("Type 1 character code exceeds its encoding");
    }

    std::string_view name;

    if (const auto found = names_.find(code); found != names_.end()) {
      name = found->second;
    } else if (pdfEncoding_) {
      auto scalar = code;

      if (winAnsi_ && code >= 128 && code < 160) {
        constexpr std::uint32_t CP1252[] = {0x20ac, 0,      0x201a, 0x192,  0x201e, 0x2026, 0x2020, 0x2021,
                                            0x2c6,  0x2030, 0x160,  0x2039, 0x152,  0,      0x17d,  0,
                                            0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
                                            0x2dc,  0x2122, 0x161,  0x203a, 0x153,  0,      0x17e,  0x178};
        scalar = CP1252[code - 128];
      }

      name = winAnsi_ ? unicodeGlyphName(scalar) : standardEncodingName(code);
    } else {
      name = encoding_[code];
    }

    return named(name, charge, 0);
  }

  Glyph named(std::string_view name, const Charge &charge, unsigned depth) const {
    account(charge, 1, sizeof(Glyph));

    if (depth > MAX_COMPOSITION_DEPTH) {
      throw Error(ErrorCode::LIMIT, "Type 1 component depth exceeded");
    }

    const auto found = chars_.find(name);

    if (found == chars_.end() || name == ".notdef") {
      unsupported("Type 1 glyph is absent");
    }

    return Outline(*this, charge, matrix_, depth).run(found->second);
  }

  std::span<const std::uint8_t> subr(std::size_t index) const {
    if (index >= subrs_.size() || subrs_[index].empty()) {
      invalid("Missing Type 1 subroutine");
    }

    return subrs_[index];
  }

  Point vector(Point p) const {
    return {matrix_.a * p.x + matrix_.c * p.y, matrix_.b * p.x + matrix_.d * p.y};
  }

private:
  static int hexValue(unsigned char c) {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }

    if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
    }

    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
  }

  void readHeader(std::span<const std::uint8_t> header, const Charge &charge) {
    account(charge, header.size());
    Tokens tokens(header, charge);
    bool fontType{}, matrixSeen{}, encodingSeen{};

    for (auto token = tokens.next(); !token.empty(); token = tokens.next()) {
      if (token == "/FontType") {
        if (tokens.number() != 1) {
          unsupported("Embedded program is not Type 1");
        }

        fontType = true;
      } else if (token == "/PaintType") {
        if (tokens.number() != 0) {
          unsupported("Type 1 stroked font paint is unsupported");
        }
      } else if (token == "/FontMatrix") {
        if (matrixSeen || tokens.next() != "[") {
          invalid("Invalid Type 1 font matrix");
        }

        matrix_ = {tokens.number(), tokens.number(), tokens.number(),
                   tokens.number(), tokens.number(), tokens.number()};

        if (tokens.next() != "]" || !std::isfinite(matrix_.a * matrix_.d - matrix_.b * matrix_.c) ||
            matrix_.a * matrix_.d == matrix_.b * matrix_.c) {
          invalid("Invalid Type 1 font matrix");
        }

        matrixSeen = true;
      } else if (token == "/Encoding") {
        if (encodingSeen) {
          invalid("Repeated Type 1 encoding");
        }

        const auto kind = tokens.next();

        if (kind == "StandardEncoding") {
          account(charge, encoding_.size(), encoding_.size() * 48);

          for (unsigned c = 0; c < encoding_.size(); ++c) {
            encoding_[c] = standardEncodingName(c);
          }
        } else if (kind == "256") {
          while ((token = tokens.next()) != "def") {
            if (token.empty()) {
              invalid("Unterminated Type 1 encoding");
            }

            if (token == "dup") {
              const auto index = tokens.integer(255);
              const auto name = tokens.next();

              if (!name.starts_with('/') || tokens.next() != "put") {
                invalid("Invalid Type 1 encoding entry");
              }

              account(charge, 1, name.size());
              encoding_[index] = name.substr(1);
            }
          }
        } else {
          unsupported("Unsupported embedded Type 1 encoding");
        }

        encodingSeen = true;
      }
    }

    if (!fontType) {
      invalid("Missing Type 1 font type");
    }
  }

  void readPrivate(std::span<const std::uint8_t> bytes, const Charge &charge) {
    Tokens tokens(bytes, charge);
    int prefix = 4;
    bool subrsSeen{};

    for (auto token = tokens.next(); !token.empty(); token = tokens.next()) {
      if (token == "/lenIV") {
        const auto n = tokens.number();

        if (std::floor(n) != n || n < -1 || n > 32) {
          unsupported("Unsupported Type 1 charstring prefix");
        }

        prefix = static_cast<int>(n);
      } else if (token == "/Subrs") {
        if (subrsSeen) {
          invalid("Repeated Type 1 subroutine array");
        }

        const auto count = tokens.integer();
        account(charge, count, count * sizeof(Bytes));
        subrs_.resize(count);
        subrsSeen = true;

        if (tokens.next() != "array") {
          unsupported("Unsupported Type 1 subroutine representation");
        }

        while ((token = tokens.next()) == "dup") {
          const auto index = tokens.integer();
          const auto length = tokens.integer(MAX_PROGRAM_BYTES);

          if (index >= count || !subrs_[index].empty()) {
            invalid("Invalid Type 1 subroutine index");
          }

          const auto marker = tokens.next();

          if (marker != "RD" && marker != "-|") {
            unsupported("Unsupported Type 1 binary reader");
          }

          subrs_[index] = program(tokens.binary(length), prefix, charge);
          const auto end = tokens.next();

          if (end != "NP" && end != "|") {
            if (end != "noaccess" || tokens.next() != "put") {
              unsupported("Unsupported Type 1 subroutine terminator");
            }
          }
        }
      }

      if (token == "/CharStrings") {
        const auto count = tokens.integer();
        bool begin{};

        for (unsigned i = 0; i < 8; ++i) {
          if (tokens.next() == "begin") {
            begin = true;
            break;
          }
        }

        if (!begin) {
          unsupported("Unsupported Type 1 character dictionary");
        }

        for (std::size_t i = 0; i < count; ++i) {
          const auto name = tokens.next();

          // The dictionary capacity can exceed the number of embedded glyphs
          // after a PDF producer subsets an existing Type 1 program.
          if (name == "end" && !chars_.empty()) {
            return;
          }

          if (!name.starts_with('/') || name.size() == 1) {
            invalid("Invalid Type 1 character name");
          }

          const auto length = tokens.integer(MAX_PROGRAM_BYTES);
          const auto marker = tokens.next();

          if (marker != "RD" && marker != "-|") {
            unsupported("Unsupported Type 1 charstring reader");
          }

          auto data = program(tokens.binary(length), prefix, charge);
          account(charge, 1, name.size() + 128);

          if (!chars_.emplace(std::string(name.substr(1)), std::move(data)).second) {
            invalid("Repeated Type 1 character");
          }

          const auto end = tokens.next();

          if (end != "ND" && end != "|-") {
            if (end != "noaccess" || tokens.next() != "def") {
              unsupported("Unsupported Type 1 character terminator");
            }
          }
        }

        if (tokens.next() != "end" || chars_.empty()) {
          invalid("Inconsistent Type 1 character count");
        }

        return;
      }
    }

    invalid("Missing Type 1 CharStrings dictionary");
  }

  static Bytes program(std::span<const std::uint8_t> bytes, int prefix, const Charge &charge) {
    if (prefix == -1) {
      account(charge, bytes.size(), bytes.size());

      return {bytes.begin(), bytes.end()};
    }

    return decode(bytes, 4330, static_cast<std::size_t>(prefix), charge);
  }
};

void Outline::append(Point p) {
  if (!std::isfinite(p.x) || !std::isfinite(p.y) || std::abs(p.x) > 1e9 || std::abs(p.y) > 1e9) {
    throw Error(ErrorCode::LIMIT, "Type 1 outline coordinate exceeds bounds");
  }

  if (++points_ > MAX_OUTLINE_POINTS) {
    throw Error(ErrorCode::LIMIT, "Type 1 outline point limit exceeded");
  }

  account(charge_, 1, 2 * sizeof(Point));
  glyph_.contours.back().push_back(p);
}

void Outline::close() {
  if (glyph_.contours.empty()) {
    return;
  }

  auto &contour = glyph_.contours.back();

  if (contour.size() < 2) {
    glyph_.contours.pop_back();
  } else if (contour.front().x != contour.back().x || contour.front().y != contour.back().y) {
    append(contour.front());
  }
}

void Outline::move(double dx, double dy) {
  point_.x += dx;
  point_.y += dy;

  if (flexing_) {
    return;
  }

  close();
  account(charge_, 1, 2 * sizeof(Contour));
  glyph_.contours.emplace_back();
  append(matrix_.map(point_));
}

void Outline::line(double dx, double dy) {
  if (glyph_.contours.empty() || flexing_) {
    invalid("Type 1 line before moveto");
  }

  point_.x += dx;
  point_.y += dy;
  append(matrix_.map(point_));
}

void Outline::flatten(Point a, Point b, Point c, Point d, unsigned depth) {
  constexpr double TOLERANCE = .0005;
  constexpr unsigned MAX_CURVE_DEPTH = 16;
  account(charge_, 1);
  const auto chord = std::hypot(d.x - a.x, d.y - a.y);
  const auto distance = [&](Point p) {
    return chord ? std::abs((p.x - a.x) * (d.y - a.y) - (p.y - a.y) * (d.x - a.x)) / chord
                 : std::hypot(p.x - a.x, p.y - a.y);
  };
  const auto polygon =
    std::hypot(b.x - a.x, b.y - a.y) + std::hypot(c.x - b.x, c.y - b.y) + std::hypot(d.x - c.x, d.y - c.y);

  if (distance(b) <= TOLERANCE && distance(c) <= TOLERANCE && polygon - chord <= TOLERANCE) {
    append(d);

    return;
  }

  if (depth == MAX_CURVE_DEPTH) {
    throw Error(ErrorCode::LIMIT, "Type 1 curve subdivision limit exceeded");
  }

  const auto mid = [](Point p, Point q) {
    return Point{(p.x + q.x) / 2, (p.y + q.y) / 2};
  };
  const auto ab = mid(a, b), bc = mid(b, c), cd = mid(c, d);
  const auto abc = mid(ab, bc), bcd = mid(bc, cd);
  const auto center = mid(abc, bcd);
  flatten(a, ab, abc, center, depth + 1);
  flatten(center, bcd, cd, d, depth + 1);
}

void Outline::curve(double ax, double ay, double bx, double by, double cx, double cy) {
  if (glyph_.contours.empty() || flexing_) {
    invalid("Type 1 curve before moveto");
  }

  const auto a = matrix_.map(point_);
  point_.x += ax;
  point_.y += ay;
  const auto b = matrix_.map(point_);
  point_.x += bx;
  point_.y += by;
  const auto c = matrix_.map(point_);
  point_.x += cx;
  point_.y += cy;
  flatten(a, b, c, matrix_.map(point_), 0);
}

void Outline::compose() {
  require(5);
  const auto baseCode = stack_[3], accentCode = stack_[4];

  if (baseCode < 0 || baseCode > 255 || accentCode < 0 || accentCode > 255 || std::floor(baseCode) != baseCode ||
      std::floor(accentCode) != accentCode) {
    invalid("Invalid Type 1 accent encoding");
  }

  if (!glyph_.contours.empty()) {
    invalid("Type 1 accent follows a drawn outline");
  }

  auto base = font_.named(standardEncodingName(static_cast<unsigned>(baseCode)), charge_, compositionDepth_ + 1);
  auto accent = font_.named(standardEncodingName(static_cast<unsigned>(accentCode)), charge_, compositionDepth_ + 1);
  const auto offset = font_.vector({stack_[1] - stack_[0], stack_[2]});

  for (auto &contour : accent.contours) {
    account(charge_, contour.size());

    for (auto &p : contour) {
      p.x += offset.x;
      p.y += offset.y;
    }
  }

  account(charge_, base.contours.size() + accent.contours.size(),
          (base.contours.size() + accent.contours.size()) * sizeof(Contour));
  base.contours.insert(base.contours.end(), std::make_move_iterator(accent.contours.begin()),
                       std::make_move_iterator(accent.contours.end()));
  glyph_.contours = std::move(base.contours);
  size_ = 0;
  ended_ = true;
}

void Outline::other() {
  const auto idValue = pop(), countValue = pop();

  if (idValue < 0 || idValue > 3 || std::floor(idValue) != idValue || countValue < 0 || countValue > double(size_) ||
      std::floor(countValue) != countValue) {
    unsupported("Unsupported Type 1 OtherSubr");
  }

  const auto id = static_cast<unsigned>(idValue);
  const auto count = static_cast<std::size_t>(countValue);
  const auto first = size_ - count;
  returnedSize_ = returnedAt_ = 0;

  if (id == 1) {
    if (count || flexing_ || glyph_.contours.empty()) {
      invalid("Invalid Type 1 flex start");
    }

    flex_[0] = point_;
    flexSize_ = 1;
    flexing_ = true;
  } else if (id == 2) {
    if (count || !flexing_ || flexSize_ == flex_.size()) {
      invalid("Invalid Type 1 flex point");
    }

    flex_[flexSize_++] = point_;
  } else if (id == 0) {
    if (count != 3 || !flexing_ || flexSize_ != 8) {
      invalid("Invalid Type 1 flex end");
    }

    // The first collected point is the reference used by the hint algorithm.
    // The six remaining points describe the two actual cubic curves.
    flexing_ = false;
    point_ = flex_[0];
    const auto cubic = [&](Point a, Point b, Point c) {
      curve(a.x - point_.x, a.y - point_.y, b.x - a.x, b.y - a.y, c.x - b.x, c.y - b.y);
    };
    cubic(flex_[2], flex_[3], flex_[4]);
    cubic(flex_[5], flex_[6], flex_[7]);
    returned_[0] = stack_[first + 1];
    returned_[1] = stack_[first + 2];
    returnedSize_ = 2;
  } else {
    if (count != 1) {
      invalid("Invalid Type 1 hint replacement");
    }

    returned_[0] = stack_[first];
    returnedSize_ = 1;
  }

  size_ = first;
}

bool Outline::escaped(unsigned op) {
  if (op == 0) {
    require(0);
  } else if (op == 1 || op == 2) {
    require(6);
    size_ = 0;
  } else if (op == 6) {
    compose();

    return true;
  } else if (op == 7) {
    require(4);

    if (widthSeen_ || stack_[3] != 0) {
      unsupported("Unsupported Type 1 vertical width");
    }

    point_ = {stack_[0], stack_[1]};
    glyph_.advance = font_.vector({stack_[2], 0}).x;
    widthSeen_ = true;
    size_ = 0;
  } else if (op == 12) {
    const auto denominator = pop(), numerator = pop();

    if (denominator == 0) {
      invalid("Type 1 division by zero");
    }

    push(numerator / denominator);
  } else if (op == 16) {
    other();
  } else if (op == 17) {
    if (returnedAt_ == returnedSize_) {
      invalid("Type 1 OtherSubr result is absent");
    }

    push(returned_[returnedAt_++]);
  } else if (op == 33) {
    require(2);
    point_ = {stack_[0], stack_[1]};
    size_ = 0;
  } else {
    unsupported("Unsupported Type 1 escaped operator");
  }

  return false;
}

void Outline::parse(std::span<const std::uint8_t> bytes, unsigned depth) {
  if (depth >= MAX_SUBR_DEPTH) {
    throw Error(ErrorCode::LIMIT, "Type 1 subroutine depth exceeded");
  }

  std::size_t at{};
  const auto byte = [&]() {
    if (at == bytes.size()) {
      invalid("Truncated Type 1 charstring operand");
    }

    return unsigned(bytes[at++]);
  };

  while (at < bytes.size()) {
    account(charge_, 1);
    const auto op = byte();

    if (op >= 32) {
      if (op <= 246) {
        push(int(op) - 139);
      } else if (op <= 250) {
        push((int(op) - 247) * 256 + int(byte()) + 108);
      } else if (op <= 254) {
        push(-(int(op) - 251) * 256 - int(byte()) - 108);
      } else {
        std::uint32_t value{};

        for (unsigned i = 0; i < 4; ++i) {
          value = (value << 8) | byte();
        }

        push(static_cast<std::int32_t>(value));
      }

      continue;
    }

    if (!widthSeen_ && op != 13 && op != 10 && op != 12) {
      invalid("Type 1 outline has no width");
    }

    if (op == 1 || op == 3) {
      require(2);
    } else if (op == 4) {
      require(1);
      move(0, stack_[0]);
    } else if (op == 5) {
      require(2);
      line(stack_[0], stack_[1]);
    } else if (op == 6 || op == 7) {
      require(1);
      line(op == 6 ? stack_[0] : 0, op == 7 ? stack_[0] : 0);
    } else if (op == 8) {
      require(6);
      curve(stack_[0], stack_[1], stack_[2], stack_[3], stack_[4], stack_[5]);
    } else if (op == 9) {
      require(0);
      close();
    } else if (op == 10) {
      const auto index = pop();

      if (index < 0 || index >= double(MAX_DICTIONARY_ITEMS) || std::floor(index) != index) {
        invalid("Invalid Type 1 subroutine index");
      }

      parse(font_.subr(static_cast<std::size_t>(index)), depth + 1);

      if (ended_) {
        return;
      }

      continue;
    } else if (op == 11) {
      if (!depth) {
        invalid("Type 1 return outside a subroutine");
      }

      return;
    } else if (op == 12) {
      if (escaped(byte())) {
        return;
      }

      continue;
    } else if (op == 13) {
      require(2);

      if (widthSeen_) {
        invalid("Repeated Type 1 width");
      }

      point_ = {stack_[0], 0};
      glyph_.advance = font_.vector({stack_[1], 0}).x;
      widthSeen_ = true;
    } else if (op == 14) {
      require(0);
      ended_ = true;

      return;
    } else if (op == 21) {
      require(2);
      move(stack_[0], stack_[1]);
    } else if (op == 22) {
      require(1);
      move(stack_[0], 0);
    } else if (op == 30 || op == 31) {
      require(4);

      if (op == 30) {
        curve(0, stack_[0], stack_[1], stack_[2], stack_[3], 0);
      } else {
        curve(stack_[0], 0, stack_[1], stack_[2], 0, stack_[3]);
      }
    } else {
      unsupported("Unsupported Type 1 operator");
    }

    size_ = 0;
  }

  invalid("Unterminated Type 1 charstring");
}

Glyph Outline::run(std::span<const std::uint8_t> bytes) {
  parse(bytes, 0);

  if (!widthSeen_ || !ended_ || flexing_) {
    invalid("Incomplete Type 1 outline");
  }

  close();

  return std::move(glyph_);
}
} // namespace

Font makeType1(std::vector<std::uint8_t> bytes, std::size_t clearLength, std::size_t encryptedLength,
               std::map<unsigned, std::string> names, bool pdfEncoding, bool winAnsi, const Charge &charge) {
  account(charge, 1, 2 * sizeof(Program));
  const auto owner = std::make_shared<const Program>(std::move(bytes), clearLength, encryptedLength, std::move(names),
                                                     pdfEncoding, winAnsi, charge);

  return [owner](std::uint32_t code, const Charge &glyphCharge) {
    return owner->glyph(code, glyphCharge);
  };
}
} // namespace reader_pdf::detail
