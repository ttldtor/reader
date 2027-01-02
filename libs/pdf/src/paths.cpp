// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "process_color.hpp"
#include "content.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <numbers>
#include <utility>

namespace reader_pdf::detail {
namespace {
constexpr double MAX_COORDINATE = 1e9;
constexpr unsigned MAX_CURVE_DEPTH = 16;
constexpr double CURVE_TOLERANCE = 0.1;

[[noreturn]] void invalid(const char *message) {
  throw Error(ErrorCode::INVALID, message);
}

[[noreturn]] void unsupported(const char *message) {
  throw Error(ErrorCode::UNSUPPORTED, message);
}

void account(const Charge &charge, std::size_t work, std::size_t bytes = 0) {
  if (charge) {
    charge(work, bytes);
  }
}

// Keep cancellation responsive during scans without invoking the application
// callback for each edge. Every edge is admitted before its arithmetic runs.
template <class T, class Action>
void chargedItems(const std::vector<T> &items, const Charge &charge, Action action) {
  constexpr std::size_t CANCEL_INTERVAL = 256;
  std::size_t first{};

  while (first < items.size()) {
    const auto count = std::min(CANCEL_INTERVAL, items.size() - first);

    account(charge, count);

    for (std::size_t i = first; i < first + count; ++i) {
      action(items[i]);
    }

    first += count;
  }
}

void checked(Point point) {
  if (!std::isfinite(point.x) || !std::isfinite(point.y) || std::abs(point.x) > MAX_COORDINATE ||
      std::abs(point.y) > MAX_COORDINATE) {
    throw Error(ErrorCode::LIMIT, "PDF path coordinate limit exceeded");
  }
}

Point add(Point a, Point b) {
  return {a.x + b.x, a.y + b.y};
}

Point subtract(Point a, Point b) {
  return {a.x - b.x, a.y - b.y};
}

Point multiply(Point a, double scale) {
  return {a.x * scale, a.y * scale};
}

double cross(Point a, Point b) {
  return a.x * b.y - a.y * b.x;
}

void append(Contour &contour, Point point, const Charge &charge) {
  checked(point);
  account(charge, 1, 2 * sizeof(Point));
  contour.push_back(point);
}

Point midpoint(Point a, Point b) {
  return multiply(add(a, b), 0.5);
}

// De Casteljau subdivision is bounded independently of authored coordinates.
void cubic(Contour &contour, Point a, Point b, Point c, Point d, unsigned depth, const Charge &charge) {
  account(charge, 1);

  const auto chord = subtract(d, a);
  const auto length = std::hypot(chord.x, chord.y);
  const auto distance = [&](Point p) {
    const auto offset = subtract(p, a);
    return length > 0 ? std::abs(cross(chord, offset)) / length : std::hypot(offset.x, offset.y);
  };
  const auto polygonLength =
    std::hypot(b.x - a.x, b.y - a.y) + std::hypot(c.x - b.x, c.y - b.y) + std::hypot(d.x - c.x, d.y - c.y);

  if (distance(b) <= CURVE_TOLERANCE && distance(c) <= CURVE_TOLERANCE && polygonLength - length <= CURVE_TOLERANCE) {
    append(contour, d, charge);
    return;
  }

  if (depth == MAX_CURVE_DEPTH) {
    throw Error(ErrorCode::LIMIT, "PDF curve subdivision limit exceeded");
  }

  const auto ab = midpoint(a, b), bc = midpoint(b, c), cd = midpoint(c, d);
  const auto abc = midpoint(ab, bc), bcd = midpoint(bc, cd);
  const auto center = midpoint(abc, bcd);

  cubic(contour, a, ab, abc, center, depth + 1, charge);
  cubic(contour, center, bcd, cd, d, depth + 1, charge);
}

std::optional<std::size_t> operandCount(std::string_view op) {
  if (op == "c" || op == "cm") {
    return 6;
  }

  if (op == "re" || op == "v" || op == "y" || op == "k" || op == "K") {
    return 4;
  }

  if (op == "rg" || op == "RG") {
    return 3;
  }

  if (op == "m" || op == "l") {
    return 2;
  }

  if (op == "w" || op == "J" || op == "j" || op == "M" || op == "g" || op == "G") {
    return 1;
  }

  if (op == "h" || op == "S" || op == "s" || op == "f" || op == "F" || op == "f*" || op == "B" || op == "B*" ||
      op == "b" || op == "b*" || op == "n" || op == "W" || op == "W*") {
    return 0;
  }

  return std::nullopt;
}

void require(std::span<const double> args, std::size_t count) {
  if (args.size() != count) {
    invalid("Incorrect PDF path operand count");
  }

  for (const auto value : args) {
    if (!std::isfinite(value)) {
      invalid("Nonfinite PDF path operand");
    }
  }
}

void current(const Path &path) {
  if (path.contours.empty() || path.contours.back().empty()) {
    invalid("PDF path has no current point");
  }
}

void begin(Path &path, Point point, const Charge &charge) {
  account(charge, 1, 2 * (sizeof(Contour) + sizeof(bool)));
  path.contours.emplace_back();
  path.closed.push_back(false);
  append(path.contours.back(), point, charge);
}

Box rectangle(const Path &path, const Charge &charge) {
  if (path.contours.size() != 1) {
    unsupported("Only rectangular PDF clipping paths are supported");
  }

  const auto &points = path.contours.front();
  auto count = points.size();

  if (count == 5 && points.front().x == points.back().x && points.front().y == points.back().y) {
    --count;
  }

  if (count != 4) {
    unsupported("Only rectangular PDF clipping paths are supported");
  }

  Box box{points[0].x, points[0].y, points[0].x, points[0].y};

  for (std::size_t i = 0; i < count; ++i) {
    account(charge, 1);

    const auto a = points[i], b = points[(i + 1) % count];

    if ((a.x == b.x) == (a.y == b.y)) {
      unsupported("Only axis-aligned nondegenerate PDF clipping rectangles are supported");
    }

    box.left = std::min(box.left, a.x);
    box.right = std::max(box.right, a.x);
    box.bottom = std::min(box.bottom, a.y);
    box.top = std::max(box.top, a.y);
  }

  // Four alternating edges must visit each bounding-box corner exactly once.
  unsigned corners{};

  for (std::size_t i = 0; i < count; ++i) {
    const auto p = points[i];

    if ((p.x != box.left && p.x != box.right) || (p.y != box.bottom && p.y != box.top)) {
      unsupported("PDF clipping path is not a rectangle");
    }

    const auto bit = 1u << ((p.x == box.right ? 1u : 0u) + (p.y == box.top ? 2u : 0u));

    if (corners & bit) {
      unsupported("PDF clipping path repeats a corner");
    }

    corners |= bit;
  }

  return box;
}

void emit(const Path &path, const Style &style, Scene &scene, bool stroke, bool evenOdd, const Charge &charge) {
  if (path.contours.empty()) {
    return;
  }

  double scale = 1;
  Matrix pen;
  if (stroke) {
    const auto &m = style.ctm;
    const auto x = std::hypot(m.a, m.b), y = std::hypot(m.c, m.d);
    constexpr double RELATIVE_TRANSFORM_TOLERANCE = 1e-8;
    if (x == 0 || y == 0) {
      unsupported("Degenerate PDF stroke");
    }
    const auto dot = (m.a / x) * (m.c / y) + (m.b / x) * (m.d / y);
    const auto determinant = m.a * m.d - m.b * m.c;
    if (std::abs(dot) <= RELATIVE_TRANSFORM_TOLERANCE &&
        std::abs(x - y) <= RELATIVE_TRANSFORM_TOLERANCE * std::max(x, y)) {
      scale = x;
    } else {
      constexpr double MIN_STROKE_SCALE = 1e-8;
      if (style.basicStructureOnly || std::min(x, y) < MIN_STROKE_SCALE ||
          std::abs(determinant) <= RELATIVE_TRANSFORM_TOLERANCE * x * y) {
        unsupported("Unsupported nonuniform PDF stroke transform");
      }
      pen = {m.a, m.b, m.c, m.d, 0, 0};
    }
  }

  account(charge, 1, 2 * sizeof(Item));

  for (const auto &contour : path.contours) {
    account(charge, contour.size(), 2 * sizeof(Contour) + 2 * contour.size() * sizeof(Point));
  }

  account(charge, path.closed.size(), 2 * path.closed.size());

  Shape shape;

  shape.contours = path.contours;
  shape.closed = path.closed;
  shape.color = stroke ? style.stroke : style.fill;
  shape.clip = style.clip;
  if (pen.a != 1 || pen.b != 0 || pen.c != 0 || pen.d != 1) {
    // Undo only the pen's linear transformation. The path was constructed
    // in page coordinates and may include earlier changes of matrix.
    shape.pen = pen;
    const auto det = pen.a * pen.d - pen.b * pen.c;
    const Matrix undo{pen.d / det, -pen.b / det, -pen.c / det, pen.a / det, 0, 0};
    for (auto &contour : shape.contours) {
      account(charge, contour.size());
      for (auto &point : contour) {
        point = undo.map(point);
        checked(point);
      }
    }
  }

  shape.effects = style.effects;
  shape.effects.alpha = stroke ? style.strokeAlpha : style.effects.alpha;
  shape.dash = style.dash;
  shape.dashPhase = style.dashPhase * scale;
  for (auto &value : shape.dash) {
    value *= scale;
  }
  shape.stroke = stroke;
  shape.evenOdd = evenOdd;
  shape.lineWidth = style.width * scale;
  shape.cap = style.cap;
  shape.join = style.join;
  shape.miterLimit = style.miterLimit;
  scene.emplace_back(std::move(shape));
}

std::uint8_t channel(double value) {
  return static_cast<std::uint8_t>(std::lround(255 * std::clamp(value, 0.0, 1.0)));
}

struct Edge {
  Point a, b;
};

struct Crossing {
  double x;
  int winding;
  const Edge *source;
};

// Reuse small coverage blocks across rows. The list records only blocks touched
// by this row, so distant subpaths never cause traversal of the gap between them.
class CoverageRow {
  static constexpr std::size_t TILE_WIDTH = 16;

  struct Tile {
    std::array<double, TILE_WIDTH> samples{};
    std::size_t generation{};
  };

  using Tiles = std::map<std::size_t, Tile>;

  static Tiles makeTiles(const Charge &charge) {
    // Some standard libraries allocate a complete sentinel node for an empty map.
    account(charge, 1, sizeof(Tile) + sizeof(std::size_t) + 4 * sizeof(void *));
    return {};
  }

  Tiles tiles_;
  std::vector<std::pair<std::size_t, Tile *>> active_;
  std::size_t row_{};
  std::size_t generation_{};

public:
  explicit CoverageRow(const Charge &charge) : tiles_(makeTiles(charge)) {
  }

  void begin(std::size_t row, const Charge &charge) {
    row_ = row;
    active_.clear();

    if (generation_ == std::numeric_limits<std::size_t>::max()) {
      account(charge, tiles_.size());
      tiles_.clear();
      generation_ = 0;
    }

    ++generation_;
  }

  void add(double begin, double end, double weight, const Charge &charge) {
    auto from = static_cast<std::size_t>(std::floor(begin));
    const auto to = static_cast<std::size_t>(std::ceil(end));

    account(charge, to - from);

    auto found = tiles_.lower_bound(from / TILE_WIDTH);

    while (from < to) {
      const auto index = from / TILE_WIDTH;

      if (found == tiles_.end() || found->first != index) {
        // Include the map node and amortized growth of the active pointer list.
        account(charge, 1,
                sizeof(Tile) + sizeof(std::size_t) + 4 * sizeof(void *) + 2 * sizeof(decltype(active_)::value_type));
        found = tiles_.try_emplace(found, index);
      }

      auto &tile = found->second;

      if (tile.generation != generation_) {
        account(charge, 1);
        tile.samples.fill(0);
        tile.generation = generation_;
        active_.emplace_back(index, &tile);
      }

      const auto offset = index * TILE_WIDTH;
      const auto limit = std::min(to, offset + TILE_WIDTH);

      // Only the two span endpoints can have fractional coverage. Interior
      // columns add the same scanline weight and need no per-pixel clipping.
      if (begin > static_cast<double>(from)) {
        tile.samples[from - offset] += weight * (std::min(end, static_cast<double>(from) + 1) - begin);
        ++from;
      }

      const auto full = limit - (end < static_cast<double>(limit) ? 1u : 0u);

      for (; from < full; ++from) {
        tile.samples[from - offset] += weight;
      }

      if (from < limit) {
        tile.samples[from - offset] += weight * (end - static_cast<double>(from));
        ++from;
      }

      ++found;
    }
  }

  template <bool Plain>
  void paintPixels(Image &image, Color color, const Charge &charge, const PaintContext &context) const {
    for (const auto &[index, tile] : active_) {
      account(charge, TILE_WIDTH);

      const auto first = index * TILE_WIDTH;
      const auto count = std::min(TILE_WIDTH, image.width - first);

      for (std::size_t x = 0; x < count; ++x) {
        const auto alpha = std::clamp(tile->samples[x], 0.0, 1.0);

        if (alpha == 0) {
          continue;
        }

        const auto offset = (row_ * image.width + first + x) * 3;

        if constexpr (Plain) {
          if (alpha == 1) {
            std::copy(color.begin(), color.end(), image.pixels.begin() + offset);
          } else {
            for (unsigned c = 0; c < 3; ++c) {
              const auto old = image.pixels[offset + c];
              image.pixels[offset + c] = static_cast<std::uint8_t>(std::lround(old + (double(color[c]) - old) * alpha));
            }
          }
        } else {
          compositePixel(image, offset, color, alpha, context);
        }
      }
    }
  }

  void paint(Image &image, Color color, const Charge &charge, const PaintContext &context) const {
    if (context.alpha == 1 && context.mask.empty() && !context.multiply && context.accumulatedAlpha.empty()) {
      paintPixels<true>(image, color, charge, context);
    } else {
      paintPixels<false>(image, color, charge, context);
    }
  }
};

void validateRaster(const Image &image) {
  if (image.width == 0 || image.height == 0 ||
      image.width > std::numeric_limits<std::size_t>::max() / image.height / 3 ||
      image.pixels.size() != image.width * image.height * 3) {
    invalid("Invalid PDF raster storage");
  }
}

// A text run paints one glyph at a time. Reuse actual vector capacity so the
// cumulative budget pays for each buffer growth, not every use of a buffer.
struct FillBuffers {
  explicit FillBuffers(const Charge &charge) : coverage(charge) {
  }

  std::vector<Edge> edges;
  std::vector<std::pair<double, double>> rowBands;
  std::vector<Crossing> crossings;
  std::vector<double> levels;
  CoverageRow coverage;
};

template <class T> void resetBuffer(std::vector<T> &buffer, std::size_t count, const Charge &charge) {
  buffer.clear();
  if (count > buffer.capacity()) {
    if (count > buffer.max_size()) {
      throw Error(ErrorCode::LIMIT, "PDF fill buffer limit exceeded");
    }
    account(charge, 1, count * sizeof(T));
    buffer.reserve(count);
  }
}

// Integrate horizontal spans on a small number of scanlines. Splitting at
// contour vertices and clip boundaries preserves bands thinner than a sample.
// Storage covers only the touched columns, never a supersampled full page.
void fill(Image &image, const std::vector<Contour> &contours, Color color, Box clip, bool evenOdd,
          const Matrix &toPixels, const Charge &charge, FillBuffers &buffers, const Matrix *glyph = nullptr,
          const PaintContext &context = {}) {
  constexpr unsigned VERTICAL_SAMPLES = 4;
  auto &[edges, rowBands, crossings, levels, coverage] = buffers;
  std::size_t count{};
  for (const auto &contour : contours) {
    account(charge, 1);
    if (contour.size() >= 3) {
      if (contour.size() > edges.max_size() - count) {
        throw Error(ErrorCode::LIMIT, "PDF edge count exceeded");
      }
      count += contour.size();
    }
  }

  crossings.clear();
  resetBuffer(edges, count, charge);
  resetBuffer(rowBands, contours.size(), charge);
  const auto mapPoint = [&](Point p) {
    return toPixels.map(glyph ? glyph->map(p) : p);
  };
  double minX = static_cast<double>(image.width), maxX = 0;
  double minY = static_cast<double>(image.height), maxY = 0;
  bool diagonal{};

  for (const auto &contour : contours) {
    account(charge, 1);

    if (contour.size() < 3) {
      continue;
    }

    double contourBottom = static_cast<double>(image.height), contourTop = 0;

    for (std::size_t i = 0; i < contour.size(); ++i) {
      const auto a = mapPoint(contour[i]), b = mapPoint(contour[(i + 1) % contour.size()]);

      checked(a);
      checked(b);
      account(charge, 1);
      edges.push_back({a, b});
      minX = std::min({minX, a.x, b.x});
      maxX = std::max({maxX, a.x, b.x});
      minY = std::min({minY, a.y, b.y});
      maxY = std::max({maxY, a.y, b.y});
      diagonal |= a.x != b.x && a.y != b.y;
      contourBottom = std::min({contourBottom, a.y, b.y});
      contourTop = std::max({contourTop, a.y, b.y});
    }

    rowBands.emplace_back(contourBottom, contourTop);
  }

  if (edges.empty() || clip.left >= clip.right || clip.bottom >= clip.top) {
    return;
  }

  const std::array corners{toPixels.map({clip.left, clip.bottom}), toPixels.map({clip.right, clip.bottom}),
                           toPixels.map({clip.right, clip.top}), toPixels.map({clip.left, clip.top})};
  Box pixels{corners[0].x, corners[0].y, corners[0].x, corners[0].y};

  for (const auto p : corners) {
    checked(p);
    pixels.left = std::min(pixels.left, p.x);
    pixels.right = std::max(pixels.right, p.x);
    pixels.bottom = std::min(pixels.bottom, p.y);
    pixels.top = std::max(pixels.top, p.y);
  }

  if (toPixels.a * toPixels.c != 0 || toPixels.b * toPixels.d != 0) {
    unsupported("Raster clip requires a quarter-turn page transformation");
  }

  const auto left = std::max({0.0, minX, pixels.left});
  const auto right = std::min({static_cast<double>(image.width), maxX, pixels.right});
  const auto bottom = std::max({0.0, minY, pixels.bottom});
  const auto top = std::min({static_cast<double>(image.height), maxY, pixels.top});

  // Intersect in floating point before conversion, including enormous off-page paths.
  if (left >= right || bottom >= top) {
    return;
  }

  // Merge affected integer row intervals before traversal. Disconnected stroke
  // pieces can be far apart vertically as well as horizontally.
  for (auto &band : rowBands) {
    const auto start = std::max(bottom, band.first);
    const auto finish = std::min(top, band.second);
    band = start < finish ? std::pair{std::floor(start), std::ceil(finish)} : std::pair{0.0, 0.0};
  }

  std::sort(rowBands.begin(), rowBands.end(), [&](const auto &a, const auto &b) {
    account(charge, 1);
    return a.first < b.first;
  });

  std::size_t bandCount{};

  for (const auto band : rowBands) {
    account(charge, 1);

    if (band.first == band.second) {
      continue;
    }

    if (bandCount && band.first <= rowBands[bandCount - 1].second) {
      rowBands[bandCount - 1].second = std::max(rowBands[bandCount - 1].second, band.second);
    } else {
      rowBands[bandCount++] = band;
    }
  }

  rowBands.resize(bandCount);

  resetBuffer(crossings, edges.size(), charge);
  resetBuffer(levels, edges.size(), charge);

  account(charge, edges.size());

  for (const auto &edge : edges) {
    // Each end vertex is also the start of the next edge, including the wrap.
    if (edge.a.y > bottom && edge.a.y < top) {
      levels.push_back(edge.a.y);
    }
  }

  std::sort(levels.begin(), levels.end(), [&](double a, double b) {
    account(charge, 1);
    return a < b;
  });
  levels.erase(std::unique(levels.begin(), levels.end()), levels.end());
  // Keep the crossing order between successive sample lines. Edges remain
  // stationary in memory after sorting and no crossing escapes this fill.
  const auto lower = [](const Edge &edge) { return std::min(edge.a.y, edge.b.y); };
  std::sort(edges.begin(), edges.end(), [&](const Edge &a, const Edge &b) {
    account(charge, 1);
    return lower(a) < lower(b);
  });
  auto pending = edges.begin();
  const auto updateCrossings = [&](double y) {
    while (pending != edges.end() && lower(*pending) <= y) {
      account(charge, 1);
      crossings.push_back({0, pending->b.y > pending->a.y ? 1 : -1, &*pending});
      ++pending;
    }
    std::size_t active{};
    std::size_t ordered = crossings.size();
    chargedItems(crossings, charge, [&](Crossing hit) {
      const auto &edge = *hit.source;
      if (std::max(edge.a.y, edge.b.y) <= y) {
        return;
      }
      hit.x = edge.a.x + (y - edge.a.y) / (edge.b.y - edge.a.y) * (edge.b.x - edge.a.x);
      if (active && hit.x < crossings[active - 1].x) {
        ordered = std::min(ordered, active);
      }
      crossings[active++] = hit;
    });
    crossings.resize(active);
    const auto byX = [&](const Crossing &a, const Crossing &b) {
      account(charge, 1);
      return a.x < b.x;
    };
    // A vertex normally changes just one edge. Repair a short disorder
    // locally and fall back to a full sort before shifts become quadratic.
    auto shifts = active * 2;
    for (auto i = ordered; i < active; ++i) {
      const auto hit = crossings[i];
      if (!byX(hit, crossings[i - 1])) {
        continue;
      }
      const auto end = crossings.begin() + i;
      const auto position = std::upper_bound(crossings.begin(), end, hit, byX);
      const auto distance = static_cast<std::size_t>(end - position);
      if (distance > shifts) {
        std::sort(crossings.begin(), crossings.end(), byX);
        break;
      }
      account(charge, distance);
      shifts -= distance;
      std::move_backward(position, end, end + 1);
      *position = hit;
    }
  };
  auto nextLevel = levels.begin();

  for (const auto band : rowBands) {
    for (auto y = static_cast<std::size_t>(band.first); y < static_cast<std::size_t>(band.second); ++y) {
      coverage.begin(y, charge);

      const auto rowTop = std::min(top, static_cast<double>(y) + 1);
      auto sliceBottom = std::max(bottom, static_cast<double>(y));

      while (sliceBottom < rowTop) {
        while (nextLevel != levels.end() && *nextLevel <= sliceBottom) {
          ++nextLevel;
        }

        const auto sliceTop = nextLevel == levels.end() ? rowTop : std::min(rowTop, *nextLevel);
        const auto height = sliceTop - sliceBottom;
        const auto samples = diagonal ? std::max(1u, static_cast<unsigned>(std::ceil(height * VERTICAL_SAMPLES)))
                                        : 1u;
        const auto weight = height / samples;

        for (unsigned sample = 0; sample < samples; ++sample) {
          account(charge, 1);
          updateCrossings(sliceBottom + (sample + 0.5) * weight);

          int winding{};
          double start{};

          for (const auto hit : crossings) {
            const bool wasInside = evenOdd ? (winding % 2 != 0) : winding != 0;
            winding += evenOdd ? 1 : hit.winding;
            const bool inside = evenOdd ? (winding % 2 != 0) : winding != 0;

            if (!wasInside && inside) {
              start = hit.x;
            } else if (wasInside && !inside) {
              const auto begin = std::max(left, start);
              const auto end = std::min(right, hit.x);

              if (begin >= end) {
                continue;
              }

              coverage.add(begin, end, weight, charge);
            }
          }
        }

        sliceBottom = sliceTop;
      }

      coverage.paint(image, color, charge, context);
    }
  }
}

// Consistent winding makes overlapping stroke pieces a single filled union.
// Blend that union once, including at caps and joins.
void polygon(std::vector<Contour> &contours, std::initializer_list<Point> points, const Charge &charge) {
  account(charge, 1, 2 * sizeof(Contour) + 2 * points.size() * sizeof(Point));

  auto &contour = contours.emplace_back(points);
  double area{};

  for (std::size_t i = 0; i < contour.size(); ++i) {
    area += cross(contour[i], contour[(i + 1) % contour.size()]);
  }

  if (area < 0) {
    std::reverse(contour.begin(), contour.end());
  }
}

void disk(std::vector<Contour> &contours, Point center, double radius, const Matrix &matrix, const Charge &charge) {
  constexpr unsigned MAX_ROUND_SEGMENTS = 4096;
  constexpr double ROUND_PIXEL_TOLERANCE = 0.25;

  const auto pixelRadius = radius * std::max(std::hypot(matrix.a, matrix.b), std::hypot(matrix.c, matrix.d));
  const auto angleStep =
    pixelRadius > ROUND_PIXEL_TOLERANCE ? std::acos(1 - ROUND_PIXEL_TOLERANCE / pixelRadius) : std::numbers::pi;
  const auto needed = std::ceil(std::numbers::pi / angleStep);

  if (!std::isfinite(needed) || needed > MAX_ROUND_SEGMENTS) {
    throw Error(ErrorCode::LIMIT, "PDF round stroke subdivision limit exceeded");
  }

  const auto segments = std::max(12u, static_cast<unsigned>(needed));

  account(charge, 1, 2 * sizeof(Contour));

  auto &contour = contours.emplace_back();

  for (unsigned i = 0; i < segments; ++i) {
    const auto angle = 2 * std::numbers::pi * i / segments;

    append(contour, {center.x + radius * std::cos(angle), center.y + radius * std::sin(angle)}, charge);
  }
}

Shape dashedShape(const Shape &shape, const Charge &charge) {
  Shape result;
  result.color = shape.color;
  result.clip = shape.clip;
  result.stroke = true;
  result.lineWidth = shape.lineWidth;
  result.pen = shape.pen;
  result.cap = shape.cap;
  result.join = shape.join;
  result.miterLimit = shape.miterLimit;
  result.effects = shape.effects;
  auto pattern = shape.dash;
  account(charge, 1, 2 * pattern.size() * sizeof(double));
  if (pattern.size() % 2) {
    pattern.insert(pattern.end(), shape.dash.begin(), shape.dash.end());
  }
  double period{};
  for (const auto length : pattern) {
    if (!std::isfinite(length) || length < 0) {
      invalid("Invalid PDF stroke dash length");
    }
    period += length;
  }
  if (!(period > 0) || !std::isfinite(shape.dashPhase)) {
    invalid("Invalid PDF stroke dash period");
  }

  for (std::size_t ci = 0; ci < shape.contours.size(); ++ci) {
    const auto &points = shape.contours[ci];
    if (points.size() < 2) {
      continue;
    }
    std::size_t slot{};
    auto phase = std::fmod(std::max(0.0, shape.dashPhase), period);
    while (phase > 0 && phase >= pattern[slot]) {
      phase -= pattern[slot];
      slot = (slot + 1) % pattern.size();
    }
    auto remaining = pattern[slot] - phase;
    Contour current;
    const auto finish = [&]() {
      if (!current.empty()) {
        account(charge, 1, 2 * sizeof(Contour) + 2 * sizeof(bool));
        result.contours.push_back(std::move(current));
        result.closed.push_back(false);
        current = {};
      }
    };
    const bool closed = ci < shape.closed.size() && shape.closed[ci];
    const auto segments = points.size() - (closed ? 0 : 1);
    for (std::size_t i = 0; i < segments; ++i) {
      const auto a = points[i], b = points[(i + 1) % points.size()];
      const auto length = std::hypot(b.x - a.x, b.y - a.y);
      if (length == 0) {
        continue;
      }
      double position{};
      while (position < length) {
        account(charge, 1);
        const auto start = Point{a.x + (b.x - a.x) * position / length, a.y + (b.y - a.y) * position / length};
        if (remaining == 0) {
          if (slot % 2 == 0 && pattern[slot] == 0) {
            append(current, start, charge);
            append(current, start, charge);
          }
          finish();
          slot = (slot + 1) % pattern.size();
          remaining = pattern[slot];
          continue;
        }
        const auto part = std::min(length - position, remaining);
        if (part <= 0) {
          throw Error(ErrorCode::LIMIT, "PDF dash subdivision is unrepresentable");
        }
        if (position + part == position) {
          // A subtraction at the previous vertex can leave a dash remainder
          // below the ULP of this segment's position. Consume that boundary;
          // each transition remains charged, including tiny authored dashes.
          remaining = 0;
          continue;
        }
        position += part;
        remaining -= part;
        if (slot % 2 == 0) {
          if (current.empty()) {
            append(current, start, charge);
          }
          append(current, {a.x + (b.x - a.x) * position / length, a.y + (b.y - a.y) * position / length}, charge);
        }
      }
    }
    finish();
  }

  return result;
}

void stroke(Image &image, const Shape &shape, const Matrix &matrix, const Charge &charge, const PaintContext &context) {
  if (!shape.dash.empty()) {
    stroke(image, dashedShape(shape, charge), matrix, charge, context);

    return;
  }
  const auto penMatrix = matrix * shape.pen;
  if (shape.lineWidth == 0) {
    // Hairlines have one device-pixel width, even with unequal page raster scales.
    for (const auto &contour : shape.contours) {
      account(charge, contour.size(), 2 * sizeof(Contour) + 2 * contour.size() * sizeof(Point));
    }

    account(charge, 1, shape.closed.size() * 2);

    Shape raster = shape;

    for (auto &contour : raster.contours) {
      for (auto &point : contour) {
        account(charge, 1);
        point = penMatrix.map(point);
        checked(point);
      }
    }

    const std::array corners{
      matrix.map({shape.clip.left, shape.clip.bottom}), matrix.map({shape.clip.right, shape.clip.bottom}),
      matrix.map({shape.clip.right, shape.clip.top}), matrix.map({shape.clip.left, shape.clip.top})};

    raster.clip = {corners[0].x, corners[0].y, corners[0].x, corners[0].y};

    for (const auto p : corners) {
      checked(p);
      raster.clip.left = std::min(raster.clip.left, p.x);
      raster.clip.right = std::max(raster.clip.right, p.x);
      raster.clip.bottom = std::min(raster.clip.bottom, p.y);
      raster.clip.top = std::max(raster.clip.top, p.y);
    }

    if (shape.clip.left >= shape.clip.right || shape.clip.bottom >= shape.clip.top) {
      return;
    }

    raster.pen = {};
    raster.lineWidth = 1;
    stroke(image, raster, Matrix{}, charge, context);
    return;
  }

  const auto radius = shape.lineWidth / 2;
  std::vector<Contour> outlines;

  for (std::size_t index = 0; index < shape.contours.size(); ++index) {
    account(charge, 1);

    const auto &input = shape.contours[index];
    const auto closed = index < shape.closed.size() && shape.closed[index];
    Contour points;

    account(charge, 1, input.size() * sizeof(Point));
    points.reserve(input.size());

    // Repeated vertices do not introduce new tangent directions. Removing them
    // keeps the adjacent nonzero segments joined, including explicit closure.
    for (const auto point : input) {
      account(charge, 1);

      if (points.empty() || point.x != points.back().x || point.y != points.back().y) {
        points.push_back(point);
      }
    }

    if (closed && points.size() > 1 && points.front().x == points.back().x && points.front().y == points.back().y) {
      points.pop_back();
    }

    if (points.size() < 2) {
      if (!points.empty() && shape.cap == 1 && (closed || input.size() > 1)) {
        disk(outlines, points.front(), radius, penMatrix, charge);
      }

      continue;
    }

    const auto count = points.size() - (closed ? 0 : 1);

    for (std::size_t i = 0; i < count; ++i) {
      account(charge, 1);

      const auto a = points[i], b = points[(i + 1) % points.size()];
      const auto delta = subtract(b, a);
      const auto length = std::hypot(delta.x, delta.y);

      if (length == 0) {
        if (shape.cap == 1) {
          disk(outlines, a, radius, penMatrix, charge);
        }

        continue;
      }

      const auto tangent = multiply(delta, 1 / length);
      const Point normal{-tangent.y * radius, tangent.x * radius};
      const auto start = !closed && i == 0 && shape.cap == 2 ? subtract(a, multiply(tangent, radius)) : a;
      const auto end = !closed && i + 1 == count && shape.cap == 2 ? add(b, multiply(tangent, radius)) : b;

      polygon(outlines, {add(start, normal), add(end, normal), subtract(end, normal), subtract(start, normal)}, charge);

      if (!closed && shape.cap == 1) {
        if (i == 0) {
          disk(outlines, a, radius, penMatrix, charge);
        }

        if (i + 1 == count) {
          disk(outlines, b, radius, penMatrix, charge);
        }
      }

      if (!closed && i + 1 == count) {
        continue;
      }

      const auto next = points[(i + 2) % points.size()];
      const auto after = subtract(next, b);
      const auto nextLength = std::hypot(after.x, after.y);

      if (nextLength == 0) {
        continue;
      }

      const auto nextTangent = multiply(after, 1 / nextLength);
      const auto turn = cross(tangent, nextTangent);

      if (shape.join == 1) {
        disk(outlines, b, radius, penMatrix, charge);
      } else if (std::abs(turn) > 1e-12) {
        const auto side = turn > 0 ? -1.0 : 1.0;
        const auto outer = add(b, multiply(normal, side));
        const Point nextNormal{-nextTangent.y * radius * side, nextTangent.x * radius * side};
        const auto nextOuter = add(b, nextNormal);
        const auto distance = cross(subtract(nextOuter, outer), nextTangent) / turn;
        const auto tip = add(outer, multiply(tangent, distance));

        if (shape.join == 0 && std::hypot(tip.x - b.x, tip.y - b.y) <= shape.miterLimit * radius) {
          polygon(outlines, {b, outer, tip, nextOuter}, charge);
        } else {
          polygon(outlines, {b, outer, nextOuter}, charge);
        }
      }
    }
  }

  if (shape.pen.a != 1 || shape.pen.b != 0 || shape.pen.c != 0 || shape.pen.d != 1) {
    for (auto &contour : outlines) {
      account(charge, contour.size());
      for (auto &point : contour) {
        point = shape.pen.map(point);
        checked(point);
      }
    }
  }
  FillBuffers buffers(charge);
  fill(image, outlines, shape.color, shape.clip, false, matrix, charge, buffers, nullptr, context);
}
} // namespace

bool pathOperator(std::string_view op, std::span<const double> args, Path &path, Style &style, Scene &scene,
                  const Charge &charge) {
  const auto count = operandCount(op);

  if (!count) {
    return false;
  }

  account(charge, 1);
  require(args, *count);

  const auto point = [&](std::size_t index) {
    const auto result = style.ctm.map({args[index], args[index + 1]});
    checked(result);
    return result;
  };

  if (op == "cm") {
    const auto next = style.ctm * Matrix{args[0], args[1], args[2], args[3], args[4], args[5]};

    for (const auto value : {next.a, next.b, next.c, next.d, next.e, next.f}) {
      if (!std::isfinite(value) || std::abs(value) > MAX_COORDINATE) {
        throw Error(ErrorCode::LIMIT, "PDF transformation limit exceeded");
      }
    }

    style.ctm = next;
  } else if (op == "rg" || op == "RG" || op == "g" || op == "G" || op == "k" || op == "K") {
    Color color;

    if (*count == 4) {
      color = processColor(args);
    } else {
      color = {channel(args[0]), channel(args[*count == 3 ? 1 : 0]), channel(args[*count == 3 ? 2 : 0])};
    }

    (op == "RG" || op == "G" || op == "K" ? style.stroke : style.fill) = color;
  } else if (op == "w" || op == "M") {
    if (args[0] < (op == "M" ? 1 : 0) || args[0] > MAX_COORDINATE) {
      invalid("Invalid PDF line width or miter limit");
    }

    (op == "w" ? style.width : style.miterLimit) = args[0];
  } else if (op == "J" || op == "j") {
    if (args[0] < 0 || args[0] > 2 || std::floor(args[0]) != args[0]) {
      invalid("Invalid PDF line cap or join");
    }

    (op == "J" ? style.cap : style.join) = static_cast<unsigned>(args[0]);
  } else if (op == "m") {
    begin(path, point(0), charge);
  } else if (op == "re") {
    begin(path, point(0), charge);
    append(path.contours.back(), style.ctm.map({args[0] + args[2], args[1]}), charge);
    append(path.contours.back(), style.ctm.map({args[0] + args[2], args[1] + args[3]}), charge);
    append(path.contours.back(), style.ctm.map({args[0], args[1] + args[3]}), charge);
    path.closed.back() = true;
  } else if (op == "l" || op == "c" || op == "v" || op == "y" || op == "h") {
    current(path);

    // closepath ends the previous subpath, but leaves its initial point current.
    // A following segment must not turn its closed join into an open join.
    if (path.closed.back() && op != "h") {
      const auto initial = path.contours.back().front();

      begin(path, initial, charge);
    }

    auto &contour = path.contours.back();

    if (op == "l") {
      append(contour, point(0), charge);
    } else if (op == "h") {
      path.closed.back() = true;
    } else {
      const auto start = contour.back();
      const auto control1 = op == "v" ? start : point(0);
      const auto control2 = op == "y" ? point(2) : point(op == "v" ? 0 : 2);
      const auto end = point(op == "c" ? 4 : 2);

      cubic(contour, start, control1, control2, end, 0, charge);
    }
  } else if (op == "W" || op == "W*") {
    path.clipping = true;
    path.evenOddClip = op == "W*";
  } else {
    if ((op == "s" || op == "b" || op == "b*") && !path.contours.empty()) {
      path.closed.back() = true;
    }

    if (op == "f" || op == "F" || op == "f*" || op == "B" || op == "B*" || op == "b" || op == "b*") {
      emit(path, style, scene, false, op.ends_with('*'), charge);
    }

    if (op == "S" || op == "s" || op == "B" || op == "B*" || op == "b" || op == "b*") {
      emit(path, style, scene, true, false, charge);
    }

    if (path.clipping) {
      try {
        const auto clip = rectangle(path, charge);
        style.clip = {std::max(style.clip.left, clip.left), std::max(style.clip.bottom, clip.bottom),
                      std::min(style.clip.right, clip.right), std::min(style.clip.top, clip.top)};
      } catch (const Error &error) {
        if (error.code() != ErrorCode::UNSUPPORTED) {
          throw;
        }
        account(charge, 1, sizeof(Clip) + 2 * path.contours.size() * sizeof(Contour));
        auto clip = std::make_shared<Clip>();
        clip->previous = style.effects.path;
        clip->evenOdd = path.evenOddClip;
        for (const auto &contour : path.contours) {
          account(charge, contour.size(), 2 * contour.size() * sizeof(Point));
          clip->contours.push_back(contour);
        }
        // No subsequent mark can escape the clip path's bounding box.
        // Narrowing the rectangle also bounds mask preparation and shadings.
        if (clip->contours.empty()) {
          style.clip = {};
        } else {
          Box bound{MAX_COORDINATE, MAX_COORDINATE, -MAX_COORDINATE, -MAX_COORDINATE};
          for (const auto &contour : clip->contours) {
            for (const auto vertex : contour) {
              account(charge, 1);
              bound.left = std::min(bound.left, vertex.x);
              bound.bottom = std::min(bound.bottom, vertex.y);
              bound.right = std::max(bound.right, vertex.x);
              bound.top = std::max(bound.top, vertex.y);
            }
          }
          style.clip = {std::max(style.clip.left, bound.left), std::max(style.clip.bottom, bound.bottom),
                        std::min(style.clip.right, bound.right), std::min(style.clip.top, bound.top)};
        }
        style.effects.path = std::move(clip);
      }
    }

    path = {};
  }

  return true;
}

namespace {
// Font outlines are flattened in font space. At small text sizes many
// successive chords project onto the same fraction of a pixel. Coalesce
// only monotone runs whose full centerline stays within the device error.
void simplifyStroke(Contour &points, const Matrix &device, const Charge &charge) {
  constexpr std::size_t MAX_CHORDS = 32;
  constexpr double MAX_PIXEL_ERROR = 1.0 / 8;
  if (points.size() < MAX_CHORDS) {
    return;
  }
  std::size_t output = 1;
  for (std::size_t first = 0; first + 1 < points.size();) {
    const auto start = device.map(points[first]);
    std::size_t end = first + 1;
    while (end + 1 < points.size() && end - first < MAX_CHORDS) {
      const auto direction = subtract(device.map(points[end + 1]), start);
      const auto length = std::hypot(direction.x, direction.y);
      if (!std::isfinite(length) || length == 0) {
        break;
      }
      const auto tangent = multiply(direction, 1 / length);
      double previous{};
      bool fits = true;
      for (auto k = first + 1; k <= end; ++k) {
        account(charge, 1);
        const auto offset = subtract(device.map(points[k]), start);
        const auto along = offset.x * tangent.x + offset.y * tangent.y;
        if (along < previous || along > length || std::abs(cross(tangent, offset)) > MAX_PIXEL_ERROR) {
          fits = false;
          break;
        }
        previous = along;
      }
      if (!fits) {
        break;
      }
      ++end;
    }
    points[output++] = points[end];
    first = end;
  }
  points.resize(output);
}
} // namespace

void paintText(Image &image, const GlyphRun &run, const Matrix &device, const Charge &charge,
               const PaintContext &context) {
  validateRaster(image);
  if (run.mode == 3) {
    return;
  }

  FillBuffers buffers(charge);
  for (const auto &letter : run.letters) {
    account(charge, 1);
    if (run.mode != 1) {
      fill(image, letter.outline->contours, run.fill, run.clip, false, device, charge, buffers, &letter.transform,
           context);
    }
    if (run.mode != 1 && run.mode != 2) {
      continue;
    }

    // Strokes require a centerline in page coordinates before expansion.
    Shape shape;
    shape.clip = run.clip;
    shape.cap = run.cap;
    shape.join = run.join;
    shape.lineWidth = run.lineWidth;
    shape.miterLimit = run.miterLimit;
    const auto &outlines = letter.outline->contours;
    account(charge, 1, outlines.size() * (sizeof(Contour) + sizeof(bool)));
    shape.closed.assign(outlines.size(), true);
    shape.contours.reserve(outlines.size());
    for (const auto &source : outlines) {
      account(charge, source.size(), source.size() * sizeof(Point));
      auto &target = shape.contours.emplace_back();
      target.reserve(source.size());
      for (auto point : source) {
        target.push_back(letter.transform.map(point));
      }
      simplifyStroke(target, device, charge);
    }
    shape.stroke = true;
    shape.color = run.stroke;
    auto strokeContext = context;
    strokeContext.alpha = run.strokeAlpha;
    paintShape(image, shape, device, charge, strokeContext);
  }
}

void paintShape(Image &image, const Shape &shape, const Matrix &toPixels, const Charge &charge,
                const PaintContext &context) {
  account(charge, 1);

  validateRaster(image);

  if (shape.stroke) {
    stroke(image, shape, toPixels, charge, context);
  } else {
    FillBuffers buffers(charge);
    fill(image, shape.contours, shape.color, shape.clip, shape.evenOdd, toPixels, charge, buffers, nullptr, context);
  }
}
} // namespace reader_pdf::detail
