// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "cff.hpp"
#include "content.hpp"
#include "fonts_metrics.hpp"
#include "mac_roman.hpp"
#include "standard_glyphs.hpp"
#include <numbers>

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
  explicit TrueType(std::vector<std::uint8_t> bytes, bool identity, const Charge &charge, bool pdfEncoding,
                    bool basicProfile)
      : storage_(std::move(bytes)), identity_(identity), pdfEncoding_(pdfEncoding), basicProfile_(basicProfile) {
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
  bool identity_{}, pdfEncoding_{}, basicProfile_{}, macCmap_{};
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

    Bytes mac;
    unsigned macFormat{};
    for (unsigned index = 0; index < entries; ++index) {
      charge(1, 0);
      const auto entry = 4 + std::size_t(index) * 8;
      const auto platform = cmap.u16(entry);
      const auto encoding = cmap.u16(entry + 2);

      if (!basicProfile_ && platform == 1 && encoding == 0) {
        const auto offset = cmap.u32(entry + 4);
        const auto format = cmap.u16(offset);
        if (format == 0 || format == 6) {
          const auto candidate = cmap.slice(offset, cmap.u16(std::size_t(offset) + 2));
          if (mac.data.empty() || format > macFormat) {
            mac = candidate;
            macFormat = format;
          }
        }
      }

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
      if (mac.data.empty()) {
        unsupported("Unicode cmap format 4 or 12 is required");
      }

      cmap_ = mac;
      cmapFormat_ = macFormat;
      macCmap_ = true;
      if (macFormat == 0) {
        cmap_.slice(0, 262);
      } else {
        const auto first = cmap_.u16(6), count = cmap_.u16(8);
        if (first > 255 || count > 256 - first) {
          unsupported("Macintosh Roman cmap exceeds one-byte codes");
        }

        cmap_.slice(10, std::size_t(count) * 2);
      }

      return;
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

    if (macCmap_) {
      auto encoded = code;
      if (pdfEncoding_ && code >= 128) {
        const auto found = std::find(MAC_ROMAN.begin(), MAC_ROMAN.end(), code);
        if (found == MAC_ROMAN.end()) {
          return 0;
        }

        encoded = static_cast<std::uint32_t>(found - MAC_ROMAN.begin()) + 128;
      }

      if (encoded > 255) {
        return 0;
      }

      if (cmapFormat_ == 0) {
        return cmap_.data[6 + encoded];
      }

      const auto first = cmap_.u16(6), count = cmap_.u16(8);
      return encoded >= first && encoded - first < count ? cmap_.u16(10 + (encoded - first) * 2) : 0;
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

// Standard outlines are original centerline designs. Curves are flattened in em
// space and stroked into connected contours. This keeps bowls smooth and avoids
// internal rectangle overlaps when text is stroked as well as filled.
constexpr double STANDARD_CURVE_TOLERANCE = .0015;
constexpr unsigned STANDARD_MAX_CURVE_DEPTH = 10;
constexpr std::size_t STANDARD_MAX_POINTS = 1024;
constexpr double STANDARD_BOLD_STROKE = .105;
constexpr double STANDARD_SERIF_STROKE = .065;
constexpr double STANDARD_SANS_STROKE = .075;
constexpr double STANDARD_SIDE_SPACE = .045;
constexpr double STANDARD_SERIF_EXTENSION = .02;
constexpr double STANDARD_MAX_BEARING_RATIO = .30;

void appendStandard(Contour &points, Point point, const Charge &charge) {
  if (points.size() == STANDARD_MAX_POINTS) {
    throw Error(ErrorCode::LIMIT, "Standard glyph outline exceeds its point limit");
  }

  charge(1, 2 * sizeof(Point));
  points.push_back(point);
}

void standardQuadratic(Contour &points, Point start, Point control, Point finish, unsigned depth,
                       const Charge &charge) {
  charge(1, 0);

  const auto chord = std::hypot(finish.x - start.x, finish.y - start.y);
  const auto polygon =
    std::hypot(control.x - start.x, control.y - start.y) + std::hypot(finish.x - control.x, finish.y - control.y);

  if (polygon - chord <= STANDARD_CURVE_TOLERANCE) {
    appendStandard(points, finish, charge);
    return;
  }

  if (depth == STANDARD_MAX_CURVE_DEPTH) {
    throw Error(ErrorCode::LIMIT, "Standard glyph curve exceeds its subdivision limit");
  }

  const auto first = midpoint(start, control);
  const auto second = midpoint(control, finish);
  const auto center = midpoint(first, second);

  standardQuadratic(points, start, first, center, depth + 1, charge);
  standardQuadratic(points, center, second, finish, depth + 1, charge);
}

double standardArea(const Contour &contour) {
  double area{};

  for (std::size_t i = 1; i < contour.size(); ++i) {
    area += contour[i - 1].x * contour[i].y - contour[i - 1].y * contour[i].x;
  }

  if (!contour.empty()) {
    area += contour.back().x * contour.front().y - contour.back().y * contour.front().x;
  }

  return area;
}

void addStandardContour(Glyph &glyph, Contour contour, bool positive, const Charge &charge) {
  if (contour.empty()) {
    return;
  }

  appendStandard(contour, contour.front(), charge);

  if ((standardArea(contour) > 0) != positive) {
    std::reverse(contour.begin(), contour.end());
  }

  charge(1, 2 * sizeof(Contour));
  glyph.contours.push_back(std::move(contour));
}

void standardStroke(Glyph &glyph, Contour points, bool closed, double thickness, bool serif, const Charge &charge) {
  points.erase(std::unique(points.begin(), points.end(),
                           [](Point a, Point b) {
                             return a.x == b.x && a.y == b.y;
                           }),
               points.end());

  if (closed && points.size() > 1 && points.front().x == points.back().x && points.front().y == points.back().y) {
    points.pop_back();
  }

  if (points.size() < 2) {
    return;
  }

  const auto half = thickness / 2;

  if (!closed && points.size() == 2 && std::hypot(points[1].x - points[0].x, points[1].y - points[0].y) < .015) {
    constexpr unsigned DOT_SEGMENTS = 12;
    const auto center = midpoint(points[0], points[1]);
    Contour dot;

    for (unsigned i = 0; i < DOT_SEGMENTS; ++i) {
      const auto angle = 2 * std::numbers::pi * i / DOT_SEGMENTS;

      appendStandard(dot, {center.x + half * std::cos(angle), center.y + half * std::sin(angle)}, charge);
    }

    addStandardContour(glyph, std::move(dot), true, charge);
    return;
  }

  const auto normal = [&](std::size_t first, std::size_t second) {
    const auto dx = points[second].x - points[first].x;
    const auto dy = points[second].y - points[first].y;
    const auto length = std::hypot(dx, dy);

    return Point{-dy / length, dx / length};
  };
  Contour left, right;

  for (std::size_t i = 0; i < points.size(); ++i) {
    charge(1, 0);

    const auto previous = i ? i - 1 : points.size() - 1;
    const auto next = i + 1 == points.size() ? 0 : i + 1;
    const auto incoming = !closed && i == 0 ? normal(i, next) : normal(previous, i);
    const auto outgoing = !closed && i + 1 == points.size() ? incoming : normal(i, next);
    const auto dot = incoming.x * outgoing.x + incoming.y * outgoing.y;
    Point offset;

    if (dot > -.999) {
      const auto scale = half / (1 + dot);
      offset = {(incoming.x + outgoing.x) * scale, (incoming.y + outgoing.y) * scale};

      const auto length = std::hypot(offset.x, offset.y);
      constexpr double MITER_LIMIT = 3;

      if (length > half * MITER_LIMIT) {
        const auto cap = half * MITER_LIMIT / length;
        offset = {offset.x * cap, offset.y * cap};
      }
    } else {
      offset = {outgoing.x * half, outgoing.y * half};
    }

    appendStandard(left, {points[i].x + offset.x, points[i].y + offset.y}, charge);
    appendStandard(right, {points[i].x - offset.x, points[i].y - offset.y}, charge);
  }

  if (closed) {
    // A counter winds opposite to its outer boundary under PDF nonzero fill.
    const auto counterClockwise = standardArea(points) > 0;
    addStandardContour(glyph, std::move(left), !counterClockwise, charge);
    addStandardContour(glyph, std::move(right), counterClockwise, charge);
    return;
  }

  for (auto it = right.rbegin(); it != right.rend(); ++it) {
    appendStandard(left, *it, charge);
  }

  addStandardContour(glyph, std::move(left), true, charge);

  if (serif) {
    // Add small terminals only at the ends of nearly vertical stems.
    for (const auto indices :
         {std::pair{std::size_t{0}, std::size_t{1}}, std::pair{points.size() - 1, points.size() - 2}}) {
      const auto tip = points[indices.first], adjacent = points[indices.second];

      if (std::abs(tip.y - adjacent.y) > .15 && std::abs(tip.x - adjacent.x) < .03) {
        const auto reach = half + STANDARD_SERIF_EXTENSION;
        Contour terminal{{tip.x - reach, tip.y - half / 2},
                         {tip.x + reach, tip.y - half / 2},
                         {tip.x + reach, tip.y + half / 2},
                         {tip.x - reach, tip.y + half / 2}};
        charge(1, 2 * terminal.size() * sizeof(Point));
        addStandardContour(glyph, std::move(terminal), true, charge);
      }
    }
  }
}

struct StandardDesign {
  std::string_view input;
  std::size_t position{};

  void skip() {
    while (position < input.size() && input[position] == ' ') {
      ++position;
    }
  }

  int number() {
    skip();

    const bool negative = position < input.size() && input[position] == '-';

    if (negative) {
      ++position;
    }

    if (position == input.size() || input[position] < '0' || input[position] > '9') {
      invalid("Invalid built-in standard glyph coordinate");
    }

    int value{};

    while (position < input.size() && input[position] >= '0' && input[position] <= '9') {
      value = value * 10 + input[position++] - '0';

      if (value > 2000) {
        invalid("Built-in standard glyph coordinate exceeds its design range");
      }
    }

    return negative ? -value : value;
  }
};

struct StandardFont {
  bool extended{};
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

    if (extended &&
        (code == 0x2018 || code == 0x2019 || code == 0x201a || code == 0x201c || code == 0x201d || code == 0x201e)) {
      auto result = glyph(code >= 0x201c ? '"' : '\'', charge);
      const bool left = code == 0x2018 || code == 0x201c;
      const bool lower = code == 0x201a || code == 0x201e;
      for (auto &contour : result.contours) {
        charge(contour.size(), 0);
        for (auto &point : contour) {
          if (left) {
            point.x = result.advance - point.x;
          }
          if (lower) {
            point.y -= .6;
          }
        }
        if (left) {
          std::reverse(contour.begin(), contour.end());
        }
      }

      return result;
    }

    if (extended && (code == 0xc5 || code == 0xe7 || code == 0xe9)) {
      auto result = glyph(code == 0xc5 ? 'A' : code == 0xe7 ? 'c' : 'e', charge);
      auto accent = glyph(code == 0xc5 ? 'o' : code == 0xe7 ? ',' : '\'', charge);
      const auto width = code == 0xc5 ? .22 : .16;
      for (auto &contour : accent.contours) {
        charge(contour.size(), 0);
        for (auto &point : contour) {
          point.x = point.x * width / accent.advance + (result.advance - width) / 2;
          point.y = code == 0xc5 ? point.y * .28 + .74 : code == 0xe7 ? point.y - .06 : point.y * .45 + .46;
        }
      }

      charge(1, accent.contours.size() * sizeof(Contour));
      result.contours.insert(result.contours.end(), std::make_move_iterator(accent.contours.begin()),
                             std::make_move_iterator(accent.contours.end()));
      return result;
    }

    if (extended && (code == 0x2020 || code == 0x2021)) {
      charge(1, sizeof(Glyph) + 3 * sizeof(Contour) + 15 * sizeof(Point));
      Glyph result;
      result.advance = .5;
      result.contours = {{{.225, -.1}, {.275, -.1}, {.275, .8}, {.225, .8}, {.225, -.1}},
                         {{.04, .5}, {.46, .5}, {.46, .55}, {.04, .55}, {.04, .5}}};
      if (code == 0x2021) {
        result.contours.push_back({{.04, .15}, {.46, .15}, {.46, .2}, {.04, .2}, {.04, .15}});
      }
      return result;
    }

    if (extended && (code == 0x2013 || code == 0x2014)) {
      auto result = glyph('-', charge);
      const auto width = code == 0x2014 ? 1.0 : .5;
      for (auto &contour : result.contours) {
        charge(contour.size(), 0);
        for (auto &point : contour) {
          point.x *= width / result.advance;
        }
      }

      result.advance = width;
      return result;
    }

    if (extended && code == 0x2022) {
      constexpr unsigned POINTS = 24;
      charge(POINTS, sizeof(Glyph) + 2 * sizeof(Contour) + (POINTS + 1) * 2 * sizeof(Point));
      Glyph result;
      result.advance = .6;
      Contour ring;
      for (unsigned n = 0; n <= POINTS; ++n) {
        const auto angle = 2 * std::numbers::pi * n / POINTS;
        ring.push_back({.3 + .11 * std::cos(angle), .28 + .11 * std::sin(angle)});
      }

      result.contours.push_back(std::move(ring));
      return result;
    }

    if (extended && code == 0xb0) {
      auto result = glyph('o', charge);
      for (auto &contour : result.contours) {
        charge(contour.size(), 0);
        for (auto &point : contour) {
          point.x *= .55;
          point.y = .55 * point.y + .46;
        }
      }

      result.advance *= .55;
      return result;
    }

    if (extended && (code == 0xab || code == 0xbb)) {
      auto first = glyph(code == 0xab ? '<' : '>', charge);
      auto second = glyph(code == 0xab ? '<' : '>', charge);
      for (auto *part : {&first, &second}) {
        for (auto &contour : part->contours) {
          charge(contour.size(), 0);
          for (auto &point : contour) {
            point.x = point.x * .6 + (part == &first ? 0 : .24);
          }
        }
      }

      charge(1, second.contours.size() * sizeof(Contour));
      first.contours.insert(first.contours.end(), std::make_move_iterator(second.contours.begin()),
                            std::make_move_iterator(second.contours.end()));
      first.advance = first.advance * .6 + .24;
      return first;
    }

    if (code < 32 || code > 126) {
      unsupported("Standard font supports printable ASCII Latin only");
    }

    Glyph result;
    result.advance = advance(code);

    if (code == 32) {
      return result;
    }

    const auto thickness = bold ? STANDARD_BOLD_STROKE : (serif ? STANDARD_SERIF_STROKE : STANDARD_SANS_STROKE);
    // Reserve the same clear space beside stems at either weight. Keep the
    // centerline design wide enough even on the narrowest punctuation.
    // Horizontal butt caps end at the design boundary, unlike vertical stems.
    const bool crossbarEnds = code == 'f' || code == 't' || code == 'I' || code == 'l';
    const auto inset = STANDARD_SIDE_SPACE + (crossbarEnds ? 0 : thickness / 2);
    const auto bearing = std::min(result.advance * STANDARD_MAX_BEARING_RATIO, inset);
    const auto width = result.advance - bearing * 2;
    StandardDesign design{standardGlyphPath(char(code))};
    Contour points;
    const auto map = [&](int x, int y) {
      const auto height = double(y) / 1000;
      const auto horizontal = mono && code == '0' ? 10 + double(x) * .8 : double(x);

      return Point{bearing + horizontal * width / 100 + (italic ? height * .2 : 0), height};
    };
    const auto point = [&]() {
      const auto x = design.number();
      const auto y = design.number();

      return map(x, y);
    };
    const auto finish = [&](bool closed) {
      standardStroke(result, std::move(points), closed, thickness, serif, charge);
      points = {};
    };

    while (design.position < design.input.size()) {
      design.skip();

      if (design.position == design.input.size()) {
        break;
      }

      charge(1, 0);

      const auto command = design.input[design.position++];

      if (command == 'M') {
        finish(false);
        appendStandard(points, point(), charge);
      } else if (command == 'L' && !points.empty()) {
        appendStandard(points, point(), charge);
      } else if (command == 'Q' && !points.empty()) {
        const auto control = point();
        const auto end = point();

        standardQuadratic(points, points.back(), control, end, 0, charge);
      } else if (command == 'Z') {
        finish(true);
      } else {
        invalid("Invalid built-in standard glyph command");
      }
    }

    finish(false);

    return result;
  }
};
} // namespace

// Own the font bytes and metadata; neither callback nor caller views are retained.
Font makeFont(FontSpec spec, const Charge &charge) {
  if (!spec.cff.empty()) {
    charge(1, spec.cff.size() + sizeof(cff::Program) * 2);
    auto font = std::make_shared<const cff::Program>(std::move(spec.cff), spec.identity, std::move(spec.glyphNames),
                                                     charge, spec.pdfEncoding, spec.winAnsi, spec.basicProfile);

    return [font = std::move(font)](std::uint32_t code, const Charge &glyphCharge) {
      return font->glyph(code, glyphCharge);
    };
  }

  if (!spec.truetype.empty()) {
    charge(1, spec.truetype.size() + sizeof(TrueType) * 2);
    auto font = std::make_shared<const TrueType>(std::move(spec.truetype), spec.identity, charge, spec.pdfEncoding,
                                                 spec.basicProfile);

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
  font.extended = !spec.basicProfile;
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
