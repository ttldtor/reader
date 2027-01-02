// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "content.hpp"
#include "fonts_metrics.hpp"

#include <algorithm>
#include <limits>
#include <memory>

namespace reader_pdf::detail {
namespace {
[[noreturn]] void invalid(const char *message) {
  throw Error(ErrorCode::INVALID, message);
}

[[noreturn]] void unsupported(const char *message) {
  throw Error(ErrorCode::UNSUPPORTED, message);
}

constexpr std::size_t MAX_POINTS = 262144;
constexpr unsigned MAX_COMPONENT_DEPTH = 16;
constexpr unsigned CURVE_STEPS = 12;

// Views never escape the owning TrueType object or a synchronous glyph call.
struct Bytes {
  std::span<const std::uint8_t> data;

  Bytes slice(std::size_t offset, std::size_t count) const {
    if (offset > data.size() || count > data.size() - offset) {
      invalid("Truncated TrueType table");
    }

    return {data.subspan(offset, count)};
  }

  unsigned u8(std::size_t offset) const {
    return slice(offset, 1).data[0];
  }

  unsigned u16(std::size_t offset) const {
    auto bytes = slice(offset, 2).data;

    return unsigned(bytes[0]) * 256 + bytes[1];
  }

  int i16(std::size_t offset) const {
    const auto value = u16(offset);

    return value < 32768 ? int(value) : int(value) - 65536;
  }

  std::uint32_t u32(std::size_t offset) const {
    auto bytes = slice(offset, 4).data;

    return (std::uint32_t(bytes[0]) << 24) | (std::uint32_t(bytes[1]) << 16) | (std::uint32_t(bytes[2]) << 8) |
           bytes[3];
  }
};

struct Cursor {
  Bytes bytes;
  std::size_t offset{};

  unsigned byte() {
    const auto value = bytes.u8(offset);
    ++offset;

    return value;
  }

  unsigned word() {
    const auto value = bytes.u16(offset);
    offset += 2;

    return value;
  }

  int signedWord() {
    const auto value = bytes.i16(offset);
    offset += 2;

    return value;
  }

  void skip(std::size_t count) {
    bytes.slice(offset, count);
    offset += count;
  }
};

struct TruePoint {
  Point point;
  bool on{};
};

struct RawGlyph {
  std::vector<TruePoint> points;
  std::vector<std::size_t> ends;
  unsigned metricGlyph{};
  double xMin{};
};

void addPoint(Contour &contour, Point point, const Charge &charge) {
  if (contour.size() >= MAX_POINTS) {
    throw Error(ErrorCode::LIMIT, "TrueType flattened contour limit exceeded");
  }

  charge(1, sizeof(Point) * 2);
  contour.push_back(point);
}

Point midpoint(Point a, Point b) {
  return {(a.x + b.x) / 2, (a.y + b.y) / 2};
}

// Keep winding order, including holes. Hints are deliberately never interpreted.
Glyph flatten(const RawGlyph &raw, double units, double advance, double origin, const Charge &charge) {
  Glyph glyph;
  glyph.advance = advance / units;
  std::size_t begin = 0;

  for (auto end : raw.ends) {
    charge(1, sizeof(Contour) * 2);
    glyph.contours.emplace_back();

    auto &contour = glyph.contours.back();
    const auto first = raw.points[begin];
    const auto last = raw.points[end];
    const auto start = first.on ? first.point : (last.on ? last.point : midpoint(last.point, first.point));
    auto current = start;
    std::size_t index = first.on ? begin + 1 : begin;
    const auto stop = last.on && !first.on ? end : end + 1;
    const auto scaled = [units, origin](Point p) {
      return Point{(p.x - origin) / units, p.y / units};
    };

    addPoint(contour, scaled(start), charge);

    while (index < stop) {
      const auto point = raw.points[index];

      if (point.on) {
        addPoint(contour, scaled(point.point), charge);
        current = point.point;
        ++index;
        continue;
      }

      const auto next = index + 1 < stop ? raw.points[index + 1] : TruePoint{start, true};
      const auto target = next.on ? next.point : midpoint(point.point, next.point);

      for (unsigned step = 1; step <= CURVE_STEPS; ++step) {
        const auto t = double(step) / CURVE_STEPS;
        const auto s = 1 - t;

        addPoint(contour,
                 scaled({s * s * current.x + 2 * s * t * point.point.x + t * t * target.x,
                         s * s * current.y + 2 * s * t * point.point.y + t * t * target.y}),
                 charge);
      }

      current = target;
      index += next.on ? 2 : 1;
    }

    addPoint(contour, scaled(start), charge);
    begin = end + 1;
  }

  return glyph;
}

class TrueType {
public:
  explicit TrueType(std::vector<std::uint8_t> bytes, bool identity, const Charge &charge)
      : storage_(std::move(bytes)), identity_(identity) {
    const Bytes source{storage_};
    const auto version = source.u32(0);

    if (version != 0x00010000 && version != 0x74727565) {
      unsupported("Only TrueType sfnt outlines are supported");
    }

    const auto count = source.u16(4);
    source.slice(12, std::size_t(count) * 16);
    charge(count, 0);

    const auto table = [&](std::uint32_t tag) {
      Bytes result{};
      bool found = false;

      for (unsigned index = 0; index < count; ++index) {
        const auto entry = 12 + std::size_t(index) * 16;

        if (source.u32(entry) == tag) {
          if (found) {
            invalid("Duplicate TrueType table");
          }

          result = source.slice(source.u32(entry + 8), source.u32(entry + 12));
          found = true;
        }
      }

      if (!found) {
        unsupported("Required TrueType table is absent");
      }

      return result;
    };

    const auto head = table(0x68656164);
    const auto maxp = table(0x6d617870);
    const auto hhea = table(0x68686561);
    head.slice(0, 54);
    hhea.slice(0, 36);
    maxp.slice(0, 6);

    if (head.u32(12) != 0x5f0f3cf5) {
      invalid("Invalid TrueType head magic");
    }

    units_ = head.u16(18);
    glyphs_ = maxp.u16(4);
    metrics_ = hhea.u16(34);
    longLoca_ = head.i16(50) == 1;

    if (units_ < 16 || units_ > 16384 || !glyphs_ || !metrics_ || metrics_ > glyphs_ ||
        (head.i16(50) != 0 && head.i16(50) != 1) || head.i16(52) != 0) {
      invalid("Invalid TrueType metrics or location format");
    }

    hmtx_ = table(0x686d7478);
    loca_ = table(0x6c6f6361);
    glyf_ = table(0x676c7966);
    hmtx_.slice(0, std::size_t(metrics_) * 4 + std::size_t(glyphs_ - metrics_) * 2);
    loca_.slice(0, std::size_t(glyphs_ + 1) * (longLoca_ ? 4 : 2));
    std::size_t previous = 0;

    for (unsigned glyph = 0; glyph <= glyphs_; ++glyph) {
      charge(1, 0);
      const auto offset = location(glyph);

      if (offset < previous || offset > glyf_.data.size()) {
        invalid("Invalid TrueType glyph location");
      }

      previous = offset;
    }

    if (!identity_) {
      selectCmap(table(0x636d6170), charge);
    }
  }

  Glyph glyph(std::uint32_t code, const Charge &charge) const {
    charge(1, 0);
    const auto id = identity_ ? code : lookup(code, charge);

    if (!id || id >= glyphs_) {
      unsupported("TrueType glyph is absent");
    }

    auto raw = readGlyph(id, 0, charge);
    const auto metric = std::min(raw.metricGlyph, metrics_ - 1);

    const auto bearingAddress = raw.metricGlyph < metrics_
                                  ? std::size_t(raw.metricGlyph) * 4 + 2
                                  : std::size_t(metrics_) * 4 + (raw.metricGlyph - metrics_) * 2;
    const auto bearing = hmtx_.i16(bearingAddress);

    // The unhinted horizontal origin is the first phantom point, xMin - lsb.
    return flatten(raw, units_, hmtx_.u16(std::size_t(metric) * 4), raw.xMin - bearing, charge);
  }

private:
  std::vector<std::uint8_t> storage_;
  bool identity_{};
  unsigned units_{}, glyphs_{}, metrics_{};
  bool longLoca_{};
  Bytes hmtx_, loca_, glyf_, cmap_;
  unsigned cmapFormat_{};

  std::size_t location(unsigned glyph) const {
    return longLoca_ ? loca_.u32(std::size_t(glyph) * 4) : loca_.u16(std::size_t(glyph) * 2) * 2;
  }

  void selectCmap(Bytes cmap, const Charge &charge) {
    if (cmap.u16(0) != 0) {
      invalid("Invalid cmap version");
    }

    const auto entries = cmap.u16(2);
    cmap.slice(4, std::size_t(entries) * 8);

    for (unsigned index = 0; index < entries; ++index) {
      charge(1, 0);
      const auto entry = 4 + std::size_t(index) * 8;
      const auto platform = cmap.u16(entry);
      const auto encoding = cmap.u16(entry + 2);

      if (platform != 0 && !(platform == 3 && (encoding == 1 || encoding == 10))) {
        continue;
      }

      const auto offset = cmap.u32(entry + 4);
      const auto format = cmap.u16(offset);

      if (format != 4 && format != 12) {
        continue;
      }

      const auto length = format == 4 ? cmap.u16(std::size_t(offset) + 2) : cmap.u32(std::size_t(offset) + 4);
      const auto candidate = cmap.slice(offset, length);

      if (format > cmapFormat_) {
        cmap_ = candidate;
        cmapFormat_ = format;
      }
    }

    if (!cmapFormat_) {
      unsupported("Unicode cmap format 4 or 12 is required");
    }

    if (cmapFormat_ == 12) {
      const auto count = cmap_.u32(12);

      if (count > (cmap_.data.size() - 16) / 12) {
        invalid("Truncated cmap groups");
      }

      std::uint32_t previous = 0;

      for (std::uint32_t index = 0; index < count; ++index) {
        charge(1, 0);
        const auto offset = 16 + std::size_t(index) * 12;
        const auto first = cmap_.u32(offset);
        const auto last = cmap_.u32(offset + 4);
        const auto glyph = cmap_.u32(offset + 8);

        if (first > last || last > 0x10ffff || (index && first <= previous) || glyph >= glyphs_ ||
            last - first >= glyphs_ - glyph) {
          invalid("Invalid Unicode cmap group");
        }

        previous = last;
      }
    } else {
      const auto twiceCount = cmap_.u16(6);

      if (!twiceCount || twiceCount % 2) {
        invalid("Invalid cmap segment count");
      }

      const auto count = twiceCount / 2;
      cmap_.slice(0, 16 + std::size_t(count) * 8);
      unsigned previous = 0;

      for (unsigned index = 0; index < count; ++index) {
        charge(1, 0);
        const auto last = cmap_.u16(14 + index * 2);
        const auto first = cmap_.u16(16 + count * 2 + index * 2);

        if (first > last || (index && first <= previous)) {
          invalid("Invalid cmap segment ordering");
        }

        previous = last;
      }

      if (previous != 0xffff) {
        invalid("Missing cmap terminator");
      }
    }
  }

  unsigned lookup(std::uint32_t code, const Charge &charge) const {
    if (code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) {
      unsupported("Invalid Unicode scalar");
    }

    if (cmapFormat_ == 12) {
      std::size_t low = 0, high = cmap_.u32(12);

      while (low < high) {
        charge(1, 0);
        const auto middle = low + (high - low) / 2;
        const auto offset = 16 + middle * 12;
        const auto first = cmap_.u32(offset);
        const auto last = cmap_.u32(offset + 4);

        if (code < first) {
          high = middle;
        } else if (code > last) {
          low = middle + 1;
        } else {
          return cmap_.u32(offset + 8) + code - first;
        }
      }

      return 0;
    }

    if (code > 0xffff) {
      return 0;
    }

    const auto count = cmap_.u16(6) / 2;

    for (unsigned index = 0; index < count; ++index) {
      charge(1, 0);
      const auto last = cmap_.u16(14 + index * 2);
      const auto first = cmap_.u16(16 + count * 2 + index * 2);

      if (code < first) {
        return 0;
      }

      if (code > last) {
        continue;
      }

      const auto delta = cmap_.u16(16 + count * 4 + index * 2);
      const auto rangeAddress = 16 + count * 6 + index * 2;
      const auto range = cmap_.u16(rangeAddress);

      if (!range) {
        return (code + delta) & 0xffff;
      }

      const auto glyph = cmap_.u16(rangeAddress + range + (code - first) * 2);

      return glyph ? (glyph + delta) & 0xffff : 0;
    }

    return 0;
  }

  RawGlyph readGlyph(unsigned id, unsigned depth, const Charge &charge) const {
    charge(1, 0);

    if (depth > MAX_COMPONENT_DEPTH) {
      throw Error(ErrorCode::LIMIT, "TrueType composite recursion limit exceeded");
    }

    if (id >= glyphs_) {
      invalid("Invalid TrueType component glyph");
    }

    RawGlyph result;
    result.metricGlyph = id;
    const auto offset = location(id);
    const auto length = location(id + 1) - offset;

    if (!length) {
      return result;
    }

    const auto bytes = glyf_.slice(offset, length);
    bytes.slice(0, 10);
    result.xMin = bytes.i16(2);
    const auto contours = bytes.i16(0);
    Cursor cursor{bytes, 10};

    if (contours >= 0) {
      readSimple(result, cursor, unsigned(contours), charge);
    } else {
      readComposite(result, cursor, depth, charge);
    }

    return result;
  }

  void readSimple(RawGlyph &result, Cursor &cursor, unsigned contours, const Charge &charge) const {
    // A blank glyph may consist solely of its ten-byte glyph header.
    if (!contours && cursor.offset == cursor.bytes.data.size()) {
      return;
    }

    charge(contours, std::size_t(contours) * sizeof(std::size_t));
    result.ends.reserve(contours);
    std::size_t count = 0;

    for (unsigned index = 0; index < contours; ++index) {
      const auto end = cursor.word();

      if (end < count) {
        invalid("Invalid TrueType contour endpoints");
      }

      result.ends.push_back(end);
      count = std::size_t(end) + 1;
    }

    const auto instructions = cursor.word();
    charge(instructions, 0);
    cursor.skip(instructions);
    charge(count, count * (sizeof(TruePoint) + sizeof(unsigned)));
    result.points.resize(count);
    std::vector<unsigned> flags;
    flags.reserve(count);

    while (flags.size() < count) {
      const auto flag = cursor.byte();
      const auto copies = (flag & 8) ? cursor.byte() + 1 : 1;

      if (copies > count - flags.size()) {
        invalid("Invalid TrueType repeated point flags");
      }

      for (unsigned copy = 0; copy < copies; ++copy) {
        flags.push_back(flag);
      }
    }

    // At most 65536 signed-16-bit deltas: a 64-bit accumulator avoids overflow.
    for (unsigned axis = 0; axis < 2; ++axis) {
      std::int64_t coordinate = 0;
      const unsigned shortBit = axis ? 4 : 2;
      const unsigned sameBit = axis ? 32 : 16;

      for (std::size_t index = 0; index < count; ++index) {
        const auto flag = flags[index];
        int delta = 0;

        if (flag & shortBit) {
          delta = int(cursor.byte()) * ((flag & sameBit) ? 1 : -1);
        } else if (!(flag & sameBit)) {
          delta = cursor.signedWord();
        }

        coordinate += delta;
        auto &point = result.points[index];
        point.on = (flag & 1) != 0;
        (axis ? point.point.y : point.point.x) = double(coordinate);
      }
    }
  }

  void readComposite(RawGlyph &result, Cursor &cursor, unsigned depth, const Charge &charge) const {
    constexpr unsigned WORDS = 1, XY = 2, SCALE = 8, MORE = 32, XY_SCALE = 64, MATRIX = 128;
    constexpr unsigned INSTRUCTIONS = 256, USE_METRICS = 512, SCALED_OFFSET = 2048, UNSCALED_OFFSET = 4096;
    unsigned flags = 0;

    do {
      flags = cursor.word();
      const auto id = cursor.word();
      int arg1 = 0, arg2 = 0;

      if (flags & WORDS) {
        arg1 = (flags & XY) ? cursor.signedWord() : int(cursor.word());
        arg2 = (flags & XY) ? cursor.signedWord() : int(cursor.word());
      } else {
        arg1 = int(cursor.byte());
        arg2 = int(cursor.byte());

        if (flags & XY) {
          arg1 = arg1 < 128 ? arg1 : arg1 - 256;
          arg2 = arg2 < 128 ? arg2 : arg2 - 256;
        }
      }

      Matrix transform;
      const auto factor = [&]() {
        return double(cursor.signedWord()) / 16384;
      };
      const auto transforms =
        unsigned(bool(flags & SCALE)) + unsigned(bool(flags & XY_SCALE)) + unsigned(bool(flags & MATRIX));

      if (transforms > 1 || ((flags & SCALED_OFFSET) && (flags & UNSCALED_OFFSET))) {
        invalid("Invalid TrueType component transform flags");
      }

      if (flags & SCALE) {
        transform.a = transform.d = factor();
      } else if (flags & XY_SCALE) {
        transform.a = factor();
        transform.d = factor();
      } else if (flags & MATRIX) {
        transform.a = factor();
        transform.b = factor();
        transform.c = factor();
        transform.d = factor();
      }

      auto child = readGlyph(id, depth + 1, charge);

      if (child.points.size() > MAX_POINTS - result.points.size() ||
          child.ends.size() > MAX_POINTS - result.ends.size()) {
        throw Error(ErrorCode::LIMIT, "TrueType composite point limit exceeded");
      }

      Point offset{double(arg1), double(arg2)};

      if (!(flags & XY)) {
        if (std::size_t(arg1) >= result.points.size() || std::size_t(arg2) >= child.points.size()) {
          unsupported("TrueType phantom-point component attachment is unsupported");
        }

        const auto parentPoint = result.points[std::size_t(arg1)].point;
        const auto childPoint = transform.map(child.points[std::size_t(arg2)].point);
        offset = {parentPoint.x - childPoint.x, parentPoint.y - childPoint.y};
      } else if (flags & SCALED_OFFSET) {
        offset = transform.map(offset);
      }

      // Default component offsets use the unscaled Microsoft convention.
      transform.e = offset.x;
      transform.f = offset.y;
      charge(child.points.size() + child.ends.size(),
             child.points.size() * sizeof(TruePoint) * 2 + child.ends.size() * sizeof(std::size_t) * 2);
      const auto base = result.points.size();

      for (auto point : child.points) {
        point.point = transform.map(point.point);
        result.points.push_back(point);
      }

      for (auto end : child.ends) {
        result.ends.push_back(base + end);
      }

      if (flags & USE_METRICS) {
        result.metricGlyph = child.metricGlyph;
      }
    } while (flags & MORE);

    if (flags & INSTRUCTIONS) {
      const auto count = cursor.word();
      charge(count, 0);
      cursor.skip(count);
    }
  }
};

// These geometric skeletons were authored for this renderer. They approximate the
// standard PDF families: proportions/serifs/slant are synthetic. Standard ASCII
// advances come from Adobe AFM measurements; these are not copied font outlines.
// Coordinates use a 4 by 6 grid. Y values a and b are one and two steps below
// the baseline for descenders. A dash lifts the pen between separate strokes.
std::string_view skeleton(char code) {
  switch (code) {
  case 'A':
    return "002640-1232";
  case 'B':
    return "00063645443303-334241301000";
  case 'C':
    return "4536160501103041";
  case 'D':
    return "00062645413000";
  case 'E':
    return "46060040-0333";
  case 'F':
    return "000646-0333";
  case 'G':
    return "45361605011030414323";
  case 'H':
    return "0006-4046-0343";
  case 'I':
    return "062646-2620-002040";
  case 'J':
    return "064641301001";
  case 'K':
    return "0006-460340";
  case 'L':
    return "060040";
  case 'M':
    return "0006224640";
  case 'N':
    return "00064046";
  case 'O':
    return "103041453616050110";
  case 'P':
    return "00063645443303";
  case 'Q':
    return "103041453616050110-2240";
  case 'R':
    return "00063645443303-2340";
  case 'S':
    return "453616050413334241301001";
  case 'T':
    return "0646-2620";
  case 'U':
    return "060110304146";
  case 'V':
    return "062046";
  case 'W':
    return "0610233046";
  case 'X':
    return "0640-0046";
  case 'Y':
    return "062346-2320";
  case 'Z':
    return "06460040";
  case 'a':
    return "0314344340-421201103041";
  case 'b':
    return "0600-0314344341301001";
  case 'c':
    return "4334140301103041";
  case 'd':
    return "4640-4334140301103041";
  case 'e':
    return "02424334140301103041";
  case 'f':
    return "10152646-0434";
  case 'g':
    return "444a3b1b0a-4334140301103041";
  case 'h':
    return "0600-0314344340";
  case 'i':
    return "2024-2625";
  case 'j':
    return "242a1b0b-2625";
  case 'k':
    return "0600-440240";
  case 'l':
    return "16262030";
  case 'm':
    return "0004-03142320-23344340";
  case 'n':
    return "0004-0314344340";
  case 'o':
    return "103041433414030110";
  case 'p':
    return "0b04-0314344341301001";
  case 'q':
    return "444b-4334140301103041";
  case 'r':
    return "0004-02133444";
  case 's':
    return "44341403123241301000";
  case 't':
    return "16112040-0434";
  case 'u':
    return "0401103041-4440";
  case 'v':
    return "042044";
  case 'w':
    return "0400224044";
  case 'x':
    return "0440-0044";
  case 'y':
    return "042044-201a0b";
  case 'z':
    return "04440040";
  case '0':
    return "103041453616050110-0145";
  case '1':
    return "052620-1040";
  case '2':
    return "05163645430040";
  case '3':
    return "06163645443323-334241301001";
  case '4':
    return "3036-360242";
  case '5':
    return "460603334241301001";
  case '6':
    return "453616050110304142331303";
  case '7':
    return "064620";
  case '8':
    return "133344453616050413-1302011030414233";
  case '9':
    return "011030414536160504133343";
  case '!':
    return "2622-2021";
  case '"':
    return "1614-3634";
  case '#':
    return "1016-3036-0444-0242";
  case '$':
    return "463606030343403000-2620";
  case '%':
    return "0046-0506161505-3031414030";
  case '&':
    return "4034160620103043";
  case '\'':
    return "2624";
  case '(':
    return "3616021030";
  case ')':
    return "1636423010";
  case '*':
    return "0424-1434-2622-0434-3404";
  case '+':
    return "0343-2125";
  case ',':
    return "21201a";
  case '-':
    return "0343";
  case '.':
    return "2021";
  case '/':
    return "0046";
  case ':':
    return "2425-2021";
  case ';':
    return "2425-21201a";
  case '<':
    return "440240";
  case '=':
    return "0444-0242";
  case '>':
    return "044200";
  case '?':
    return "053646432322-2021";
  case '@':
    return "403000064646413121243444";
  case '[':
    return "36161030";
  case '\\':
    return "0640";
  case ']':
    return "16363010";
  case '^':
    return "042644";
  case '_':
    return "0040";
  case '`':
    return "1635";
  case '{':
    return "36162403122030";
  case '|':
    return "2620";
  case '}':
    return "16362443122010";
  case '~':
    return "03142443";
  default:
    return {};
  }
}

struct StandardFont {
  bool mono{}, serif{}, bold{}, italic{};

  double advance(std::uint32_t code) const {
    if (mono) {
      return .6;
    }

    const auto &widths = serif ? (bold ? (italic ? TIMES_BOLDITALIC_WIDTHS : TIMES_BOLD_WIDTHS)
                                       : (italic ? TIMES_ITALIC_WIDTHS : TIMES_ROMAN_WIDTHS))
                               : (bold ? (italic ? HELVETICA_BOLDOBLIQUE_WIDTHS : HELVETICA_BOLD_WIDTHS)
                                       : (italic ? HELVETICA_OBLIQUE_WIDTHS : HELVETICA_WIDTHS));

    return double(widths[code - 32]) / 1000;
  }

  Glyph glyph(std::uint32_t code, const Charge &charge) const {
    charge(1, 0);

    if (code < 32 || code > 126) {
      unsupported("Standard font supports printable ASCII Latin only");
    }

    const auto widthAdvance = advance(code);
    Glyph result;
    result.advance = widthAdvance;

    if (code == 32) {
      return result;
    }

    const auto design = skeleton(char(code));

    if (design.empty()) {
      unsupported("Standard font glyph is absent");
    }

    const auto thickness = bold ? .105 : .075;
    const auto width = widthAdvance - .16;
    const auto map = [&](char x, char y) {
      const int row = y == 'a' ? -1 : y == 'b' ? -2 : y - '0';
      const auto height = row * .115;

      return Point{.08 + double(x - '0') * width / 4 + (italic ? height * .2 : 0), height};
    };
    std::optional<Point> previous;

    for (std::size_t index = 0; index < design.size();) {
      if (design[index] == '-') {
        previous.reset();
        ++index;
        continue;
      }

      const auto point = map(design[index], design[index + 1]);
      index += 2;

      if (previous) {
        const auto dx = point.x - previous->x;
        const auto dy = point.y - previous->y;
        const auto length = std::hypot(dx, dy);

        if (length > 0) {
          const auto nx = -dy / length * thickness / 2;
          const auto ny = dx / length * thickness / 2;
          charge(1, sizeof(Contour) * 2 + sizeof(Point) * 10);
          // Overlap segment ends so joined strokes stay connected at small sizes.
          const Point start{previous->x - ny / 2, previous->y + nx / 2};
          const Point finish{point.x + ny / 2, point.y - nx / 2};
          result.contours.push_back({{start.x + nx, start.y + ny},
                                     {start.x - nx, start.y - ny},
                                     {finish.x - nx, finish.y - ny},
                                     {finish.x + nx, finish.y + ny},
                                     {start.x + nx, start.y + ny}});

          if (serif && std::abs(dy) > .15 && std::abs(dx) < .02) {
            // Small horizontal terminals distinguish the original serif variant.
            for (auto end : {*previous, point}) {
              charge(1, sizeof(Contour) * 2 + sizeof(Point) * 10);
              const auto half = thickness;
              result.contours.push_back({{end.x - half, end.y - thickness / 3},
                                         {end.x + half, end.y - thickness / 3},
                                         {end.x + half, end.y + thickness / 3},
                                         {end.x - half, end.y + thickness / 3},
                                         {end.x - half, end.y - thickness / 3}});
            }
          }
        }
      }

      previous = point;
    }

    return result;
  }
};
} // namespace

// Own the font bytes and metadata; neither callback nor caller views are retained.
Font makeFont(FontSpec spec, const Charge &charge) {
  if (!spec.truetype.empty()) {
    charge(1, spec.truetype.size() + sizeof(TrueType) * 2);
    auto font = std::make_shared<const TrueType>(std::move(spec.truetype), spec.identity, charge);

    return [font = std::move(font)](std::uint32_t code, const Charge &glyphCharge) {
      return font->glyph(code, glyphCharge);
    };
  }

  auto base = std::string_view(spec.base);

  if (base.size() > 7 && base[6] == '+' && std::all_of(base.begin(), base.begin() + 6, [](char c) {
        return c >= 'A' && c <= 'Z';
      })) {
    base.remove_prefix(7);
  }

  StandardFont font;
  const auto separator = base.find('-');
  const auto family = base.substr(0, separator);
  const auto variant = separator == base.npos ? std::string_view{} : base.substr(separator + 1);

  if (family == "Helvetica" || family == "Courier") {
    if (!variant.empty() && variant != "Bold" && variant != "Oblique" && variant != "BoldOblique") {
      unsupported("Unknown standard font variant");
    }

    font.mono = family == "Courier";
    font.bold = spec.bold || variant == "Bold" || variant == "BoldOblique";
    font.italic = spec.italic || variant == "Oblique" || variant == "BoldOblique";
  } else if (family == "Times") {
    if (variant != "Roman" && variant != "Bold" && variant != "Italic" && variant != "BoldItalic") {
      unsupported("Unknown standard font variant");
    }

    font.serif = true;
    font.bold = spec.bold || variant == "Bold" || variant == "BoldItalic";
    font.italic = spec.italic || variant == "Italic" || variant == "BoldItalic";
  } else {
    unsupported("Unknown standard font");
  }

  if (spec.identity) {
    unsupported("Standard fonts do not provide identity glyph IDs");
  }

  charge(1, sizeof(StandardFont) * 2);

  return [font](std::uint32_t code, const Charge &glyphCharge) {
    return font.glyph(code, glyphCharge);
  };
}
} // namespace reader_pdf::detail
