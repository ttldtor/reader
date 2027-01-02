// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "cff_names.hpp"
#include "content.hpp"

#include <algorithm>
#include <charconv>
#include <map>
#include <memory>

namespace reader_pdf::detail::cff {
[[noreturn]] inline void invalid(const char *text) {
  throw Error(ErrorCode::INVALID, text);
}

[[noreturn]] inline void unsupported(const char *text) {
  throw Error(ErrorCode::UNSUPPORTED, text);
}

inline void account(const Charge &charge, std::size_t work, std::size_t bytes = 0) {
  if (charge) {
    charge(work, bytes);
  }
}

struct Cursor {
  std::span<const std::uint8_t> bytes;
  std::size_t at{};

  std::span<const std::uint8_t> take(std::size_t count) {
    if (at > bytes.size() || count > bytes.size() - at) {
      invalid("Truncated CFF data");
    }

    auto result = bytes.subspan(at, count);
    at += count;

    return result;
  }

  unsigned byte() {
    return take(1)[0];
  }

  std::uint32_t integer(unsigned width) {
    if (width < 1 || width > 4) {
      invalid("Invalid CFF offset size");
    }

    std::uint32_t result{};
    for (auto v : take(width)) {
      result = (result << 8) | v;
    }

    return result;
  }
};

using Index = std::vector<std::span<const std::uint8_t>>;

inline Index index(Cursor &cursor, const Charge &charge) {
  const auto count = cursor.integer(2);
  if (!count) {
    return {};
  }

  const auto size = cursor.byte();
  if (size < 1 || size > 4) {
    invalid("Invalid CFF index offset size");
  }

  account(charge, count + 1, (count + 1) * sizeof(std::uint32_t) + count * sizeof(Index::value_type));
  std::vector<std::uint32_t> offsets;
  offsets.reserve(count + 1);
  for (std::size_t i = 0; i <= count; ++i) {
    const auto offset = cursor.integer(size);
    if (!offset || (i && offset < offsets.back())) {
      invalid("Invalid CFF index offset order");
    }

    offsets.push_back(offset);
  }

  if (offsets.front() != 1) {
    invalid("Invalid CFF first index offset");
  }

  const auto data = cursor.take(offsets.back() - 1);
  Index result;
  result.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    result.push_back(data.subspan(offsets[i] - 1, offsets[i + 1] - offsets[i]));
  }

  return result;
}

inline double operand(Cursor &cursor, unsigned op, bool dict) {
  if (op >= 32 && op <= 246) {
    return int(op) - 139;
  }

  if (op >= 247 && op <= 250) {
    return (op - 247) * 256 + cursor.byte() + 108;
  }

  if (op >= 251 && op <= 254) {
    return -int((op - 251) * 256 + cursor.byte() + 108);
  }

  if (op == 28) {
    const auto value = cursor.integer(2);

    return value < 32768 ? int(value) : int(value) - 65536;
  }

  if ((dict && op == 29) || (!dict && op == 255)) {
    const auto raw = cursor.integer(4);
    const auto value = raw < 0x80000000u ? std::int64_t(raw) : std::int64_t(raw) - 0x100000000ll;

    return dict ? static_cast<double>(value) : static_cast<double>(value) / 65536;
  }

  if (dict && op == 30) {
    std::string number;
    bool end{};
    while (!end) {
      const auto pair = cursor.byte();
      for (const auto digit : {pair >> 4, pair & 15}) {
        if (digit == 15) {
          end = true;
          break;
        }

        if (number.size() > 60 || digit == 13) {
          invalid("Invalid CFF real number");
        }

        if (digit <= 9) {
          number += char('0' + digit);
        } else if (digit == 10) {
          number += '.';
        } else if (digit == 11) {
          number += 'e';
        } else if (digit == 12) {
          number += "e-";
        } else {
          number += '-';
        }
      }
    }

    double value{};
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size() || !std::isfinite(value)) {
      invalid("Invalid CFF real operand");
    }

    return value;
  }

  invalid("Invalid CFF numeric operand");
}

using Dict = std::map<unsigned, std::vector<double>>;

inline Dict dictionary(std::span<const std::uint8_t> bytes, const Charge &charge) {
  Cursor cursor{bytes};
  std::vector<double> stack;
  Dict result;
  account(charge, 1, 48 * sizeof(double));
  stack.reserve(48);
  while (cursor.at < bytes.size()) {
    account(charge, 1);
    auto op = cursor.byte();
    if (op >= 28) {
      if (stack.size() == 48) {
        invalid("CFF dictionary stack overflow");
      }

      stack.push_back(operand(cursor, op, true));
      continue;
    }

    if (op == 12) {
      op = 1200 + cursor.byte();
    }

    account(charge, 1, 96 + stack.size() * sizeof(double));
    if (!result.emplace(op, stack).second) {
      invalid("Duplicate CFF dictionary operator");
    }

    stack.clear();
  }

  if (!stack.empty()) {
    invalid("Unterminated CFF dictionary operand");
  }

  return result;
}

inline std::size_t offset(double value) {
  if (value < 0 || value > 0x7fffffffu || std::floor(value) != value) {
    invalid("Invalid CFF integer offset");
  }

  return static_cast<std::size_t>(value);
}

inline const std::vector<double> *find(const Dict &dict, unsigned op, std::size_t count) {
  const auto found = dict.find(op);
  if (found == dict.end()) {
    return nullptr;
  }

  if (found->second.size() != count) {
    invalid("Incorrect CFF dictionary operand count");
  }

  return &found->second;
}

inline double scalar(const Dict &dict, unsigned op, double defaultValue) {
  const auto values = find(dict, op, 1);

  return values ? values->front() : defaultValue;
}

inline Matrix matrix(const Dict &dict, Matrix fallback) {
  const auto values = find(dict, 1207, 6);
  if (!values) {
    return fallback;
  }

  Matrix result{(*values)[0], (*values)[1], (*values)[2], (*values)[3], (*values)[4], (*values)[5]};
  const auto determinant = result.a * result.d - result.b * result.c;
  if (!std::isfinite(determinant) || determinant == 0) {
    invalid("Invalid CFF font matrix");
  }

  return result;
}

struct Private {
  Index subrs;
  double defaultWidth{};
  double nominalWidth{};
  Matrix transform{.001, 0, 0, .001, 0, 0};
};

class Program;

class CharString {
public:
  CharString(const Program &font, const Private &privateData, const Charge &charge)
      : font_(font), private_(privateData), charge_(charge) {
    account(charge_, 1, MAX_STACK * sizeof(double));
    stack_.reserve(MAX_STACK);
  }

  Glyph run(std::span<const std::uint8_t> program);

private:
  static constexpr std::size_t MAX_STACK = 48;
  static constexpr std::size_t MAX_POINTS = 262144;
  static constexpr unsigned MAX_CALL_DEPTH = 10;
  static constexpr unsigned MAX_HINTS = 96;
  static constexpr double CURVE_TOLERANCE = .0005;
  static constexpr unsigned MAX_CURVE_DEPTH = 16;

  const Program &font_;
  const Private &private_;
  const Charge &charge_;
  std::vector<double> stack_;
  std::array<double, 32> transient_{};
  Glyph glyph_;
  Point point_;
  bool widthSeen_{};
  bool finished_{};
  unsigned hints_{};
  std::size_t points_{};

  void execute(std::span<const std::uint8_t> bytes, unsigned depth, bool subroutine);
  void escaped(unsigned op);
  void drawing(unsigned op);
  void flex(unsigned op);
  void width(std::size_t required);
  void stems();
  double pop();
  void push(double value);
  void arguments(bool condition);
  void close();
  void move(double dx, double dy);
  void line(double dx, double dy);
  void curve(double ax, double ay, double bx, double by, double cx, double cy);
  void flatten(Point a, Point b, Point c, Point d, unsigned depth);
  void append(Point point);
};

class Program {
public:
  Program(std::vector<std::uint8_t> storage, bool identity, std::map<unsigned, std::string> names, const Charge &charge,
          bool pdfEncoding = false, bool winAnsi = false)
      : storage_(std::move(storage)), identity_(identity), names_(std::move(names)), pdfEncoding_(pdfEncoding),
        winAnsi_(winAnsi) {
    Cursor cursor{storage_};
    if (cursor.byte() != 1 || cursor.byte() != 0) {
      unsupported("Unsupported CFF version");
    }

    const auto header = cursor.byte();
    const auto offsetSize = cursor.byte();
    if (header < 4 || header > storage_.size() || offsetSize < 1 || offsetSize > 4) {
      invalid("Invalid CFF header");
    }

    cursor.at = header;
    auto namesIndex = index(cursor, charge);
    const auto tops = index(cursor, charge);
    strings_ = index(cursor, charge);
    globals_ = index(cursor, charge);
    if (namesIndex.size() != 1 || tops.size() != 1) {
      unsupported("CFF font sets are unsupported");
    }

    const auto top = dictionary(tops.front(), charge);
    if (scalar(top, 1206, 2) != 2 || top.contains(1208)) {
      unsupported("Unsupported CFF charstring type or synthetic font");
    }

    cid_ = top.contains(1230);
    if (identity_ != cid_) {
      unsupported("PDF and CFF character sets disagree");
    }

    const auto *charstrings = find(top, 17, 1);
    if (!charstrings) {
      invalid("Missing CFF charstrings");
    }

    Cursor chars{storage_, offset(charstrings->front())};
    chars_ = index(chars, charge);
    if (chars_.empty()) {
      invalid("Empty CFF charstrings");
    }

    const auto charset = offset(scalar(top, 15, 0));
    readCharset(charset, charge);
    const auto transform = matrix(top, {.001, 0, 0, .001, 0, 0});
    if (cid_) {
      const auto *array = find(top, 1236, 1);
      const auto *selection = find(top, 1237, 1);
      if (!array || !selection) {
        invalid("Missing CFF CID font dictionaries");
      }

      Cursor fds{storage_, offset(array->front())};
      const auto fontDicts = index(fds, charge);
      if (fontDicts.empty() || fontDicts.size() > 256) {
        invalid("Invalid CFF font dictionary count");
      }

      account(charge, fontDicts.size(), fontDicts.size() * sizeof(Private));
      privates_.reserve(fontDicts.size());
      for (auto fd : fontDicts) {
        const auto values = dictionary(fd, charge);
        // An explicit FD matrix is concatenated with the Top DICT matrix.
        const auto local = values.contains(1207) ? transform * matrix(values, {}) : transform;
        privates_.push_back(readPrivate(values, local, charge));
      }

      readSelection(offset(selection->front()), charge);
    } else {
      privates_.push_back(readPrivate(top, transform, charge));
      readEncoding(offset(scalar(top, 16, 0)), charge);
    }
  }

  Program(const Program &) = delete;
  Program &operator=(const Program &) = delete;

  Glyph glyph(std::uint32_t code, const Charge &charge) const {
    account(charge, 1);
    std::size_t id{};
    if (identity_) {
      const auto found = std::find(charset_.begin(), charset_.end(), code);
      account(charge, charset_.size());
      if (found == charset_.end()) {
        unsupported("CFF CID glyph is absent");
      }

      id = static_cast<std::size_t>(found - charset_.begin());
    } else {
      auto named = names_.find(code);
      if (named != names_.end()) {
        id = namedGlyph(named->second, charge);
      } else if (pdfEncoding_) {
        auto scalar = code;
        if (winAnsi_ && code >= 128 && code < 160) {
          constexpr std::array<std::uint32_t, 32> CP1252{0x20ac, 0,      0x201a, 0x192,  0x201e, 0x2026, 0x2020, 0x2021,
                                                         0x2c6,  0x2030, 0x160,  0x2039, 0x152,  0,      0x17d,  0,
                                                         0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
                                                         0x2dc,  0x2122, 0x161,  0x203a, 0x153,  0,      0x17e,  0x178};
          scalar = CP1252[code - 128];
        }
        id = namedGlyph(winAnsi_ ? unicodeGlyphName(scalar) : standardEncodingName(code), charge);
      } else {
        if (code > 255) {
          unsupported("CFF character code is outside its encoding");
        }

        id = encoding_[code];
      }
    }

    if (!id || id >= chars_.size()) {
      unsupported("CFF glyph is absent");
    }

    CharString reader(*this, privates_[cid_ ? selection_[id] : 0], charge);

    return reader.run(chars_[id]);
  }

  const Index &globals() const {
    return globals_;
  }

private:
  std::vector<std::uint8_t> storage_;
  bool identity_{}, cid_{};
  std::map<unsigned, std::string> names_;
  bool pdfEncoding_{}, winAnsi_{};
  Index strings_, globals_, chars_;
  std::vector<unsigned> charset_;
  std::vector<Private> privates_;
  std::vector<std::uint8_t> selection_;
  std::array<std::size_t, 256> encoding_{};

  std::string_view string(unsigned sid) const {
    if (sid < std::size(CFF_STANDARD_STRINGS)) {
      return CFF_STANDARD_STRINGS[sid];
    }

    if (sid - 391 >= strings_.size()) {
      invalid("Invalid CFF string identifier");
    }

    const auto bytes = strings_[sid - 391];

    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
  }

  std::size_t namedGlyph(std::string_view name, const Charge &charge) const {
    if (name == ".notdef") {
      unsupported("Undefined PDF encoding glyph");
    }

    for (std::size_t i = 1; i < charset_.size(); ++i) {
      account(charge, 1);
      if (string(charset_[i]) == name) {
        return i;
      }
    }

    unsupported("Named CFF glyph is absent");
  }

  Private readPrivate(const Dict &dict, Matrix transform, const Charge &charge) const {
    Private result;
    result.transform = transform;
    const auto *region = find(dict, 18, 2);
    if (!region) {
      return result;
    }

    const auto start = offset((*region)[1]);
    Cursor source{storage_, start};
    const auto values = dictionary(source.take(offset((*region)[0])), charge);
    result.defaultWidth = scalar(values, 20, 0);
    result.nominalWidth = scalar(values, 21, 0);
    if (const auto *subrs = find(values, 19, 1)) {
      const auto relative = offset(subrs->front());
      if (relative > storage_.size() - start) {
        invalid("Invalid CFF private subroutine offset");
      }

      Cursor local{storage_, start + relative};
      result.subrs = index(local, charge);
    }

    return result;
  }

  void readCharset(std::size_t location, const Charge &charge) {
    account(charge, chars_.size(), chars_.size() * sizeof(unsigned));
    charset_.reserve(chars_.size());
    charset_.push_back(0);
    if (location == 0) {
      if (cid_ || chars_.size() > 229) {
        invalid("Invalid predefined CFF charset");
      }

      for (std::size_t i = 1; i < chars_.size(); ++i) {
        charset_.push_back(static_cast<unsigned>(i));
      }

      return;
    }

    if (location <= 2) {
      unsupported("Predefined CFF expert charset is unsupported");
    }

    Cursor cursor{storage_, location};
    const auto format = cursor.byte();
    if (format > 2) {
      invalid("Invalid CFF charset format");
    }

    while (charset_.size() < chars_.size()) {
      const auto first = cursor.integer(2);
      const auto extra = format ? cursor.integer(format) : 0;
      if (extra >= chars_.size() - charset_.size() || first + extra > 65535) {
        invalid("CFF charset range overflow");
      }

      for (unsigned j = 0; j <= extra; ++j) {
        charset_.push_back(first + j);
      }
    }

    account(charge, charset_.size(), charset_.size() * sizeof(unsigned));
    auto sorted = charset_;
    std::sort(sorted.begin(), sorted.end(), [&](unsigned a, unsigned b) {
      account(charge, 1);
      return a < b;
    });
    if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) {
      invalid("Duplicate CFF charset entry");
    }
  }

  void readEncoding(std::size_t location, const Charge &charge) {
    if (location == 0) {
      for (unsigned code = 0; code < 256; ++code) {
        const auto target = standardEncodingName(code);
        if (target == ".notdef") {
          continue;
        }

        for (std::size_t i = 1; i < charset_.size(); ++i) {
          account(charge, 1);
          if (string(charset_[i]) == target) {
            encoding_[code] = i;
            break;
          }
        }
      }

      return;
    }

    if (location == 1) {
      unsupported("CFF expert encoding is unsupported");
    }

    Cursor cursor{storage_, location};
    const auto raw = cursor.byte();
    const auto format = raw & 127;
    const auto count = cursor.byte();
    if (format > 1) {
      invalid("Invalid CFF encoding format");
    }

    std::size_t glyph = 1;
    const auto add = [&](unsigned code) {
      account(charge, 1);
      if (code > 255 || glyph >= chars_.size() || encoding_[code]) {
        invalid("Invalid CFF encoding range");
      }

      encoding_[code] = glyph++;
    };
    for (unsigned i = 0; i < count; ++i) {
      const auto first = cursor.byte();
      const auto extra = format ? cursor.byte() : 0;
      for (unsigned j = 0; j <= extra; ++j) {
        add(first + j);
      }
    }

    if (raw & 128) {
      const auto supplements = cursor.byte();
      for (unsigned i = 0; i < supplements; ++i) {
        const auto code = cursor.byte();
        const auto sid = cursor.integer(2);
        const auto found = std::find(charset_.begin(), charset_.end(), sid);
        account(charge, charset_.size());
        if (found == charset_.end()) {
          invalid("CFF encoding supplement has no glyph");
        }

        encoding_[code] = static_cast<std::size_t>(found - charset_.begin());
      }
    }
  }

  void readSelection(std::size_t location, const Charge &charge) {
    account(charge, chars_.size(), chars_.size());
    selection_.resize(chars_.size());
    Cursor cursor{storage_, location};
    const auto format = cursor.byte();
    if (format == 0) {
      const auto bytes = cursor.take(chars_.size());
      std::copy(bytes.begin(), bytes.end(), selection_.begin());
    } else if (format == 3) {
      const auto count = cursor.integer(2);
      unsigned previous = cursor.integer(2);
      if (!count || previous != 0) {
        invalid("Invalid CFF FDSelect ranges");
      }

      for (unsigned i = 0; i < count; ++i) {
        const auto font = cursor.byte();
        const auto next = cursor.integer(2);
        if (next <= previous || next > chars_.size()) {
          invalid("Invalid CFF FDSelect range");
        }

        std::fill(selection_.begin() + previous, selection_.begin() + next, static_cast<std::uint8_t>(font));
        previous = next;
      }

      if (previous != chars_.size()) {
        invalid("Incomplete CFF FDSelect coverage");
      }
    } else {
      unsupported("Unsupported CFF FDSelect format");
    }

    for (auto selection : selection_) {
      if (selection >= privates_.size()) {
        invalid("CFF FDSelect references a missing font");
      }
    }
  }
};

inline void CharString::arguments(bool condition) {
  if (!condition) {
    invalid("Incorrect Type2 operand count");
  }
}

inline double CharString::pop() {
  arguments(!stack_.empty());
  const auto value = stack_.back();
  stack_.pop_back();

  return value;
}

inline void CharString::push(double value) {
  if (!std::isfinite(value) || std::abs(value) > 1e9) {
    throw Error(ErrorCode::LIMIT, "Type2 operand exceeds numeric bounds");
  }

  if (stack_.size() == MAX_STACK) {
    invalid("Type2 operand stack overflow");
  }

  stack_.push_back(value);
}

inline void CharString::width(std::size_t required) {
  if (!widthSeen_) {
    glyph_.advance = private_.defaultWidth;
    if (stack_.size() == required + 1) {
      glyph_.advance = private_.nominalWidth + stack_.front();
      stack_.erase(stack_.begin());
    }

    widthSeen_ = true;
  }
}

inline void CharString::stems() {
  if (!widthSeen_) {
    width(stack_.size() & ~std::size_t{1});
  }

  arguments(stack_.size() % 2 == 0);
  const auto count = stack_.size() / 2;
  if (count > MAX_HINTS - hints_) {
    invalid("Too many Type2 stem hints");
  }

  hints_ += static_cast<unsigned>(count);
  stack_.clear();
}

inline void CharString::append(Point point) {
  if (!std::isfinite(point.x) || !std::isfinite(point.y) || std::abs(point.x) > 1e9 || std::abs(point.y) > 1e9) {
    throw Error(ErrorCode::LIMIT, "CFF outline coordinate exceeds bounds");
  }

  if (points_++ >= MAX_POINTS) {
    throw Error(ErrorCode::LIMIT, "CFF outline point limit exceeded");
  }

  account(charge_, 1, 2 * sizeof(Point));
  glyph_.contours.back().push_back(point);
}

inline void CharString::close() {
  if (glyph_.contours.empty()) {
    return;
  }

  auto &contour = glyph_.contours.back();
  if (contour.size() < 2) {
    glyph_.contours.pop_back();
    return;
  }

  if (contour.front().x != contour.back().x || contour.front().y != contour.back().y) {
    append(contour.front());
  }
}

inline void CharString::move(double dx, double dy) {
  close();
  point_.x += dx;
  point_.y += dy;
  account(charge_, 1, 2 * sizeof(Contour));
  glyph_.contours.emplace_back();
  append(private_.transform.map(point_));
}

inline void CharString::line(double dx, double dy) {
  if (glyph_.contours.empty()) {
    invalid("Type2 drawing before moveto");
  }

  point_.x += dx;
  point_.y += dy;
  append(private_.transform.map(point_));
}

inline void CharString::flatten(Point a, Point b, Point c, Point d, unsigned depth) {
  account(charge_, 1);
  const auto length = std::hypot(d.x - a.x, d.y - a.y);
  const auto distance = [&](Point p) {
    return length ? std::abs((p.x - a.x) * (d.y - a.y) - (p.y - a.y) * (d.x - a.x)) / length
                  : std::hypot(p.x - a.x, p.y - a.y);
  };
  const auto polygonLength =
    std::hypot(b.x - a.x, b.y - a.y) + std::hypot(c.x - b.x, c.y - b.y) + std::hypot(d.x - c.x, d.y - c.y);
  if (distance(b) <= CURVE_TOLERANCE && distance(c) <= CURVE_TOLERANCE && polygonLength - length <= CURVE_TOLERANCE) {
    append(d);
    return;
  }

  if (depth >= MAX_CURVE_DEPTH) {
    throw Error(ErrorCode::LIMIT, "CFF cubic subdivision limit exceeded");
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

inline void CharString::curve(double ax, double ay, double bx, double by, double cx, double cy) {
  if (glyph_.contours.empty()) {
    invalid("Type2 curve before moveto");
  }

  const auto a = private_.transform.map(point_);
  point_.x += ax;
  point_.y += ay;
  const auto b = private_.transform.map(point_);
  point_.x += bx;
  point_.y += by;
  const auto c = private_.transform.map(point_);
  point_.x += cx;
  point_.y += cy;
  const auto d = private_.transform.map(point_);
  for (auto p : {a, b, c, d}) {
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || std::abs(p.x) > 1e9 || std::abs(p.y) > 1e9) {
      throw Error(ErrorCode::LIMIT, "CFF cubic coordinate exceeds bounds");
    }
  }

  flatten(a, b, c, d, 0);
}

inline void CharString::flex(unsigned op) {
  const auto &s = stack_;
  if (op == 34) {
    arguments(s.size() == 7);
    curve(s[0], 0, s[1], s[2], s[3], 0);
    curve(s[4], 0, s[5], -s[2], s[6], 0);
  } else if (op == 35) {
    arguments(s.size() == 13);
    curve(s[0], s[1], s[2], s[3], s[4], s[5]);
    curve(s[6], s[7], s[8], s[9], s[10], s[11]);
  } else if (op == 36) {
    arguments(s.size() == 9);
    curve(s[0], s[1], s[2], s[3], s[4], 0);
    curve(s[5], 0, s[6], s[7], s[8], -s[1] - s[3] - s[7]);
  } else {
    arguments(s.size() == 11);
    const auto dx = s[0] + s[2] + s[4] + s[6] + s[8];
    const auto dy = s[1] + s[3] + s[5] + s[7] + s[9];
    const bool horizontal = std::abs(dx) > std::abs(dy);
    curve(s[0], s[1], s[2], s[3], s[4], s[5]);
    curve(s[6], s[7], s[8], s[9], horizontal ? s[10] : -dx, horizontal ? -dy : s[10]);
  }

  stack_.clear();
}

inline void CharString::escaped(unsigned op) {
  if (op == 0) {
    arguments(stack_.empty());
    return;
  }

  if (op >= 34 && op <= 37) {
    flex(op);
    return;
  }

  if (op == 3 || op == 4 || op == 10 || op == 11 || op == 12 || op == 15 || op == 24) {
    const auto b = pop(), a = pop();
    if (op == 3) {
      push(a != 0 && b != 0);
    } else if (op == 4) {
      push(a != 0 || b != 0);
    } else if (op == 10) {
      push(a + b);
    } else if (op == 11) {
      push(a - b);
    } else if (op == 12) {
      if (b == 0) {
        invalid("Type2 division by zero");
      }

      push(a / b);
    } else if (op == 15) {
      push(a == b);
    } else {
      push(a * b);
    }

    return;
  }

  if (op == 5 || op == 9 || op == 14 || op == 26) {
    const auto a = pop();
    if (op == 5) {
      push(a == 0);
    } else if (op == 9) {
      push(std::abs(a));
    } else if (op == 14) {
      push(-a);
    } else {
      if (a < 0) {
        invalid("Type2 square root of negative operand");
      }

      push(std::sqrt(a));
    }

    return;
  }

  if (op == 18) {
    pop();
  } else if (op == 20 || op == 21) {
    const auto slot = pop();
    if (slot < 0 || slot >= transient_.size() || std::floor(slot) != slot) {
      invalid("Invalid Type2 transient array index");
    }

    const auto i = static_cast<std::size_t>(slot);
    if (op == 20) {
      transient_[i] = pop();
    } else {
      push(transient_[i]);
    }
  } else if (op == 22) {
    const auto v2 = pop(), v1 = pop(), s2 = pop(), s1 = pop();
    push(v1 <= v2 ? s1 : s2);
  } else if (op == 27) {
    const auto a = pop();
    push(a);
    push(a);
  } else if (op == 28) {
    const auto b = pop(), a = pop();
    push(b);
    push(a);
  } else if (op == 29) {
    const auto value = pop();
    if (stack_.empty() || std::floor(value) != value) {
      invalid("Invalid Type2 index operand");
    }

    const auto i = static_cast<std::size_t>(std::clamp(value, 0.0, static_cast<double>(stack_.size() - 1)));
    push(stack_[stack_.size() - 1 - i]);
  } else if (op == 30) {
    const auto shift = pop(), length = pop();
    if (length < 0 || length > stack_.size() || std::floor(length) != length || std::floor(shift) != shift) {
      invalid("Invalid Type2 roll operands");
    }

    const auto n = static_cast<std::size_t>(length);
    if (n) {
      const auto delta = static_cast<int>(shift) % static_cast<int>(n);
      const auto right = static_cast<std::size_t>(delta < 0 ? delta + static_cast<int>(n) : delta);
      std::rotate(stack_.end() - n, stack_.end() - right, stack_.end());
    }
  } else {
    throw Error(ErrorCode::UNSUPPORTED, "Unsupported Type2 escaped operator " + std::to_string(op));
  }
}

inline void CharString::drawing(unsigned op) {
  const auto &s = stack_;
  if (op == 4 || op == 21 || op == 22) {
    const auto count = op == 21 ? 2 : 1;
    width(count);
    arguments(s.size() == static_cast<std::size_t>(count));
    move(op == 4 ? 0 : s[0], op == 4 ? s[0] : (op == 21 ? s[1] : 0));
  } else if (op == 5) {
    arguments(!s.empty() && s.size() % 2 == 0);
    for (std::size_t i = 0; i < s.size(); i += 2) {
      line(s[i], s[i + 1]);
    }
  } else if (op == 6 || op == 7) {
    arguments(!s.empty());
    bool horizontal = op == 6;
    for (auto delta : s) {
      line(horizontal ? delta : 0, horizontal ? 0 : delta);
      horizontal = !horizontal;
    }
  } else if (op == 8) {
    arguments(!s.empty() && s.size() % 6 == 0);
    for (std::size_t i = 0; i < s.size(); i += 6) {
      curve(s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
    }
  } else if (op == 24) {
    arguments(s.size() >= 8 && (s.size() - 2) % 6 == 0);
    for (std::size_t i = 0; i + 2 < s.size(); i += 6) {
      curve(s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
    }

    line(s[s.size() - 2], s.back());
  } else if (op == 25) {
    arguments(s.size() >= 8 && (s.size() - 6) % 2 == 0);
    std::size_t i{};
    for (; i + 6 < s.size(); i += 2) {
      line(s[i], s[i + 1]);
    }

    curve(s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
  } else if (op == 26 || op == 27) {
    arguments(s.size() >= 4 && (s.size() % 4 == 0 || s.size() % 4 == 1));
    std::size_t i{};
    auto extra = s.size() % 4 ? s[i++] : 0;
    for (; i < s.size(); i += 4) {
      if (op == 26) {
        curve(extra, s[i], s[i + 1], s[i + 2], 0, s[i + 3]);
      } else {
        curve(s[i], extra, s[i + 1], s[i + 2], s[i + 3], 0);
      }

      extra = 0;
    }
  } else if (op == 30 || op == 31) {
    arguments(s.size() >= 4 && (s.size() % 4 == 0 || s.size() % 4 == 1));
    std::size_t i{};
    bool horizontal = op == 31;
    while (i + 3 < s.size()) {
      const bool lastExtra = i + 5 == s.size();
      if (horizontal) {
        curve(s[i], 0, s[i + 1], s[i + 2], lastExtra ? s[i + 4] : 0, s[i + 3]);
      } else {
        curve(0, s[i], s[i + 1], s[i + 2], s[i + 3], lastExtra ? s[i + 4] : 0);
      }

      i += lastExtra ? 5 : 4;
      horizontal = !horizontal;
    }
  } else {
    unsupported("Unsupported Type2 drawing operator");
  }

  stack_.clear();
}

inline void CharString::execute(std::span<const std::uint8_t> bytes, unsigned depth, bool subroutine) {
  if (depth > MAX_CALL_DEPTH) {
    throw Error(ErrorCode::LIMIT, "Type2 subroutine call depth exceeded");
  }

  Cursor cursor{bytes};
  while (cursor.at < bytes.size()) {
    account(charge_, 1);
    const auto op = cursor.byte();
    if (op >= 32 || op == 28) {
      push(operand(cursor, op, false));
      continue;
    }

    if (op == 10 || op == 29) {
      const auto id = pop();
      const auto &subrs = op == 10 ? private_.subrs : font_.globals();
      const auto bias = subrs.size() < 1240 ? 107 : (subrs.size() < 33900 ? 1131 : 32768);
      const auto target = id + bias;
      if (target < 0 || target >= subrs.size() || std::floor(target) != target) {
        invalid("Invalid Type2 subroutine reference");
      }

      execute(subrs[static_cast<std::size_t>(target)], depth + 1, true);
      if (finished_) {
        return;
      }
    } else if (op == 11) {
      if (!subroutine || cursor.at != bytes.size()) {
        invalid("Invalid Type2 subroutine return");
      }

      return;
    } else if (op == 12) {
      escaped(cursor.byte());
    } else if (op == 1 || op == 3 || op == 18 || op == 23 || op == 19 || op == 20) {
      stems();
      if (op == 19 || op == 20) {
        cursor.take((hints_ + 7) / 8);
      }
    } else if (op == 14) {
      if (!widthSeen_) {
        width(stack_.size() >= 4 ? 4 : 0);
      }

      if (stack_.size() == 4) {
        unsupported("Type2 endchar accent composition is unsupported");
      }

      arguments(stack_.empty());
      close();
      finished_ = true;

      return;
    } else {
      drawing(op);
    }
  }

  invalid("Missing Type2 endchar or return");
}

inline Glyph CharString::run(std::span<const std::uint8_t> program) {
  execute(program, 0, false);
  if (!finished_) {
    invalid("Unfinished Type2 charstring");
  }

  glyph_.advance *= private_.transform.a;
  if (!std::isfinite(glyph_.advance)) {
    invalid("Unrepresentable CFF advance");
  }

  return std::move(glyph_);
}
} // namespace reader_pdf::detail::cff
