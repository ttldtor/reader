// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "process_color.hpp"
#include "syntax.hpp"
#include "fax.hpp"
#include "jbig2.hpp"

namespace reader_pdf::detail {
namespace {
Matrix toDevice(Box crop, unsigned rotation, double width, double height) {
  const auto dx = crop.right - crop.left;
  const auto dy = crop.top - crop.bottom;
  const Matrix origin{1, 0, 0, 1, -crop.left, -crop.bottom};

  switch (rotation) {
  case 90:
    return Matrix{0, height / dx, width / dy, 0, 0, 0} * origin;
  case 180:
    return Matrix{-width / dx, 0, 0, height / dy, width, 0} * origin;
  case 270:
    return Matrix{0, -height / dx, -width / dy, 0, width, height} * origin;
  default:
    return Matrix{width / dx, 0, 0, -height / dy, 0, height} * origin;
  }
}

Matrix inverse(Matrix matrix) {
  const auto [a, b, c, d, e, f] = matrix;
  const auto det = a * d - b * c;
  if (!std::isfinite(det) || det == 0) {
    fail(ErrorCode::LIMIT, "Invalid PDF device matrix");
  }

  return {d / det, -b / det, -c / det, a / det, (c * f - d * e) / det, (b * e - a * f) / det};
}

std::size_t sample(double unit, std::size_t count) {
  const auto index = std::floor(unit * static_cast<double>(count) + 1e-10);

  return std::min(count - 1, static_cast<std::size_t>(index));
}

struct RasterBox {
  std::size_t left{}, bottom{}, right{}, top{};
  bool operator==(const RasterBox &) const = default;
};

RasterBox bounds(const Image &image, const Matrix &matrix, Box box) {
  const std::array corners{matrix.map({box.left, box.bottom}), matrix.map({box.right, box.bottom}),
                           matrix.map({box.right, box.top}), matrix.map({box.left, box.top})};
  Box result{double(image.width), double(image.height), 0, 0};
  for (const auto p : corners) {
    if (!std::isfinite(p.x) || !std::isfinite(p.y)) {
      fail(ErrorCode::LIMIT, "Unrepresentable PDF raster bound");
    }
    result.left = std::min(result.left, p.x);
    result.right = std::max(result.right, p.x);
    result.bottom = std::min(result.bottom, p.y);
    result.top = std::max(result.top, p.y);
  }
  const auto x = [&](double value) {
    return static_cast<std::size_t>(std::clamp(value, 0.0, double(image.width)));
  };
  const auto y = [&](double value) {
    return static_cast<std::size_t>(std::clamp(value, 0.0, double(image.height)));
  };

  return {x(std::floor(result.left)), y(std::floor(result.bottom)), x(std::ceil(result.right)),
          y(std::ceil(result.top))};
}

Color imageColor(const Scan &scan, std::span<const std::uint8_t> samples, std::size_t offset) {
  if (!scan.palette && scan.decode[0] == 0 && scan.decode[1] == 1 && scan.decode[2] == 0 && scan.decode[3] == 1 &&
      scan.decode[4] == 0 && scan.decode[5] == 1) {
    if (scan.components == 3) {
      return {samples[offset], samples[offset + 1], samples[offset + 2]};
    }
    if (scan.components == 1) {
      return {samples[offset], samples[offset], samples[offset]};
    }
  }
  std::array<double, 4> components{};
  for (unsigned c = 0; c < scan.components; ++c) {
    components[c] = scan.decode[c * 2] + samples[offset + c] / 255.0 * (scan.decode[c * 2 + 1] - scan.decode[c * 2]);
  }
  if (scan.palette) {
    const auto high = scan.palette->size() - 1;
    const auto raw = scan.indexed ? std::round(components[0]) : components[0] * high;
    const auto position = std::clamp(raw, 0.0, double(high));
    const auto first = static_cast<std::size_t>(position), last = std::min(first + 1, high);
    Color color;
    for (unsigned c = 0; c < 3; ++c) {
      color[c] = static_cast<std::uint8_t>(
        std::lround((*scan.palette)[first][c] +
                    (position - first) * (double((*scan.palette)[last][c]) - (*scan.palette)[first][c])));
    }

    return color;
  }
  const auto channel = [](double value) {
    return static_cast<std::uint8_t>(std::lround(255 * std::clamp(value, 0.0, 1.0)));
  };
  if (scan.components == 4) {
    return processColor(components);
  }

  return {channel(components[0]), channel(components[scan.components == 1 ? 0 : 1]),
          channel(components[scan.components == 1 ? 0 : 2])};
}

// Interpolate colors after mapping the samples. In particular palette indices
// are labels, so averaging two indices can select an unrelated third color.
Color sampleImage(const Scan &scan, std::span<const std::uint8_t> samples, Point uv) {
  const auto read = [&](std::size_t x, std::size_t y) {
    return imageColor(scan, samples, (y * scan.width + x) * scan.components);
  };
  if (!scan.interpolate) {
    return read(sample(uv.x, scan.width), sample(1 - uv.y, scan.height));
  }

  const auto center = [](double position, std::size_t size) {
    return std::clamp(position * size - 0.5, 0.0, static_cast<double>(size - 1));
  };
  const auto x = center(uv.x, scan.width);
  const auto y = center(1 - uv.y, scan.height);
  const auto left = static_cast<std::size_t>(x), top = static_cast<std::size_t>(y);
  const auto right = std::min(left + 1, scan.width - 1), bottom = std::min(top + 1, scan.height - 1);
  const auto a = read(left, top), b = read(right, top), c = read(left, bottom), d = read(right, bottom);
  Color result;
  for (std::size_t channel = 0; channel < result.size(); ++channel) {
    const auto upper = a[channel] + (x - left) * (b[channel] - a[channel]);
    const auto lower = c[channel] + (x - left) * (d[channel] - c[channel]);
    result[channel] = static_cast<std::uint8_t>(upper + (y - top) * (lower - upper) + 0.5);
  }

  return result;
}

// Axis-aligned nearest-neighbour sampling is separable. Keep the column map
// on the stack in bounded strips, even for unusually wide output rasters.
void paintAligned(Image &out, const Scan &scan, std::span<const std::uint8_t> samples, RasterBox area, const Box &clip,
                  const Matrix &toPage, const Matrix &toUnit, Budget &budget, const PaintContext &context) {
  constexpr std::size_t STRIP_WIDTH = 512;
  constexpr auto OUTSIDE = std::numeric_limits<std::size_t>::max();
  std::array<std::size_t, STRIP_WIDTH> columns;
  const bool rgb = scan.components == 3 && !scan.palette && scan.decode == Scan{}.decode;
  // Resolve the 256 possible palette or grayscale values once for a large scan.
  std::array<Color, 256> colors;
  const bool lookup = scan.components == 1 && (area.right - area.left) * (area.top - area.bottom) >= colors.size();
  if (lookup) {
    for (std::size_t n = 0; n < colors.size(); ++n) {
      const auto value = static_cast<std::uint8_t>(n);
      colors[n] = imageColor(scan, {&value, 1}, 0);
    }
  }
  const bool opaque =
    context.alpha == 1 && context.mask.empty() && !context.multiply && context.accumulatedAlpha.empty();
  for (auto left = area.left; left < area.right; left += STRIP_WIDTH) {
    const auto count = std::min(area.right - left, STRIP_WIDTH);
    for (std::size_t i = 0; i < count; ++i) {
      const Point center{double(left + i) + 0.5, 0};
      const auto x = toPage.map(center).x, u = toUnit.map(center).x;
      columns[i] =
        x >= clip.left && x < clip.right && u >= 0 && u < 1 ? sample(u, scan.width) * scan.components : OUTSIDE;
    }
    for (auto y = area.bottom; y < area.top; ++y) {
      budget.charge(count);
      const Point center{0, double(y) + 0.5};
      const auto pageY = toPage.map(center).y, v = toUnit.map(center).y;
      if (!(pageY >= clip.bottom && pageY < clip.top && v >= 0 && v < 1)) {
        continue;
      }
      const auto row = sample(1 - v, scan.height) * scan.width * scan.components;
      auto offset = (y * out.width + left) * 3;
      for (std::size_t i = 0; i < count; ++i, offset += 3) {
        if (columns[i] == OUTSIDE) {
          continue;
        }
        const auto src = row + columns[i];
        if (rgb && opaque) {
          std::copy_n(samples.data() + src, 3, out.pixels.data() + offset);
        } else {
          const auto color = lookup ? colors[samples[src]] : imageColor(scan, samples, src);
          compositePixel(out, offset, color, 1, context);
        }
      }
    }
  }
}

// Owners belong to the synchronous paint stack. A decoder may reenter the
// document, while the immutable source remains held by renderPage.
std::span<const std::uint8_t> imageSamplesForPaint(const Scan &scan, std::span<const std::uint8_t> source,
                                                   const DecodeImage &decode, Budget &budget,
                                                   std::size_t &remainingSamples, std::vector<std::uint8_t> &decoded,
                                                   std::vector<std::uint8_t> &expanded) {
  auto samples = scan.samples   ? std::span<const std::uint8_t>(*scan.samples)
                 : scan.encoded ? std::span<const std::uint8_t>(*scan.encoded)
                                : source.subspan(scan.offset, scan.length);
  const auto count = byteCount(scan.width, scan.height, scan.components, budget.limits.maxDecodedBytes);
  if (scan.fax || scan.jbig2) {
    if (count > remainingSamples) {
      fail(ErrorCode::LIMIT, "PDF decoded monochrome image budget exceeded");
    }
    remainingSamples -= count;
    if (scan.jbig2) {
      const auto globals = scan.jbig2Globals ? std::span<const std::uint8_t>(*scan.jbig2Globals)
                                             : std::span<const std::uint8_t>{};
      decoded = decodeJbig2(samples, globals, scan.width, scan.height, budget);
    } else {
      decoded = decodeFax(samples, scan.width, scan.height, scan.faxOptions, budget);
    }
    samples = decoded;
  } else if (scan.encoding) {
    const auto sampleWidth = scan.packedFlate ? (scan.width + 7) / 8 : scan.width;
    const auto packedCount = byteCount(sampleWidth, scan.height, scan.components, budget.limits.maxDecodedBytes);
    if (count > remainingSamples || (scan.packedFlate && packedCount > remainingSamples - count)) {
      fail(ErrorCode::LIMIT, "PDF decoded image budget exceeded");
    }

    remainingSamples -= count;
    if (scan.packedFlate) {
      remainingSamples -= packedCount;
    }

    decoded = decode(samples, *scan.encoding, sampleWidth, scan.height, scan.components, budget.stop);
    cancelled(budget.stop);
    if (decoded.size() != packedCount) {
      fail(ErrorCode::INVALID, "PDF decoder returned an unexpected sample count");
    }

    if (scan.packedFlate) {
      budget.allocate(count);
      expanded.resize(count);
      for (std::size_t y = 0; y < scan.height; ++y) {
        budget.charge(scan.width);
        for (std::size_t x = 0; x < scan.width; ++x) {
          const auto byte = decoded[y * sampleWidth + x / 8];
          expanded[y * scan.width + x] = ((byte >> (7 - x % 8)) & 1) ? 255 : 0;
        }
      }

      samples = expanded;
    } else {
      samples = decoded;
    }
  }

  return samples;
}

void paintImage(Image &out, const Placement &placement, const Scan &scan, const Matrix &device,
                std::span<const std::uint8_t> source, const DecodeImage &decode, Budget &budget,
                std::size_t &remainingSamples, const PaintContext &context) {
  const auto &clip = placement.clip;
  if (clip.left >= clip.right || clip.bottom >= clip.top) {
    return;
  }
  const auto toPage = inverse(device);
  const auto imageToDevice = device * placement.transform;
  const auto toUnit = inverse(imageToDevice);
  const auto clipBounds = bounds(out, device, clip);
  const auto imageBounds = bounds(out, imageToDevice, {0, 0, 1, 1});
  RasterBox area{std::max(clipBounds.left, imageBounds.left), std::max(clipBounds.bottom, imageBounds.bottom),
                 std::min(clipBounds.right, imageBounds.right), std::min(clipBounds.top, imageBounds.top)};
  if (area.left >= area.right || area.bottom >= area.top) {
    return;
  }
  std::vector<std::uint8_t> decoded, expanded, alphaDecoded, alphaExpanded;
  const auto samples = imageSamplesForPaint(scan, source, decode, budget, remainingSamples, decoded, expanded);
  const auto alpha = scan.alpha ? imageSamplesForPaint(*scan.alpha, source, decode, budget, remainingSamples,
                                                       alphaDecoded, alphaExpanded)
                                : std::span<const std::uint8_t>{};
  if (!scan.alpha && !scan.stencil && !scan.interpolate && toUnit.b == 0 && toUnit.c == 0 && toPage.b == 0 &&
      toPage.c == 0) {
    paintAligned(out, scan, samples, area, clip, toPage, toUnit, budget, context);
    return;
  }
  auto samplesPerPixel = scan.interpolate ? 4u : 1u;
  if (scan.alpha) {
    samplesPerPixel += scan.alpha->interpolate ? 4u : 1u;
  }
  for (auto y = area.bottom; y < area.top; ++y) {
    for (unsigned tap = 0; tap < samplesPerPixel; ++tap) {
      budget.charge(area.right - area.left);
    }
    for (auto x = area.left; x < area.right; ++x) {
      const Point center{double(x) + 0.5, double(y) + 0.5};
      const auto p = toPage.map(center);
      if (!(p.x >= clip.left && p.x < clip.right && p.y >= clip.bottom && p.y < clip.top)) {
        continue;
      }
      const auto uv = toUnit.map(center);
      if (!(uv.x >= 0 && uv.x < 1 && uv.y >= 0 && uv.y < 1)) {
        continue;
      }
      auto color = sampleImage(scan, samples, uv);
      double coverage = 1;
      if (scan.stencil) {
        coverage = 1 - color[0] / 255.0;
        color = placement.stencilColor;
      } else if (scan.alpha) {
        coverage = sampleImage(*scan.alpha, alpha, uv)[0] / 255.0;
      }

      compositePixel(out, (y * out.width + x) * 3, color, coverage, context);
    }
  }
}

std::optional<double> shadePosition(const Shading &shade, Point p) {
  const auto &c = shade.coordinates;
  if (!shade.radial) {
    const auto dx = c[2] - c[0], dy = c[3] - c[1], length = dx * dx + dy * dy;
    if (length == 0) {
      return {};
    }

    return ((p.x - c[0]) * dx + (p.y - c[1]) * dy) / length;
  }
  const auto dx = c[3] - c[0], dy = c[4] - c[1], dr = c[5] - c[2];
  const auto x = p.x - c[0], y = p.y - c[1];
  const auto a = dx * dx + dy * dy - dr * dr;
  const auto b = -2 * (x * dx + y * dy + c[2] * dr);
  const auto d = x * x + y * y - c[2] * c[2];
  constexpr double EQUATION_TOLERANCE = 1e-12;
  if (std::abs(a) < EQUATION_TOLERANCE) {
    if (std::abs(b) < EQUATION_TOLERANCE) {
      return {};
    }

    return -d / b;
  }
  const auto discriminant = b * b - 4 * a * d;
  if (discriminant < 0) {
    return {};
  }
  const auto root = std::sqrt(discriminant);
  const auto first = (-b - root) / (2 * a), last = (-b + root) / (2 * a);
  std::optional<double> result;
  for (const auto t : {first, last}) {
    if (c[2] + t * dr >= 0 && (!result || t > *result)) {
      result = t;
    }
  }

  return result;
}

void paintShading(Image &out, const Shading &shade, const Matrix &device, Budget &budget, const PaintContext &context) {
  if (shade.clip.left >= shade.clip.right || shade.clip.bottom >= shade.clip.top) {
    return;
  }
  const auto toShade = inverse(device * shade.transform);
  const auto toPage = inverse(device);
  const auto area = bounds(out, device, shade.clip);
  for (auto y = area.bottom; y < area.top; ++y) {
    budget.charge(area.right - area.left);
    for (auto x = area.left; x < area.right; ++x) {
      const Point p{double(x) + .5, double(y) + .5};
      const auto page = toPage.map(p);
      if (page.x < shade.clip.left || page.x >= shade.clip.right || page.y < shade.clip.bottom ||
          page.y >= shade.clip.top) {
        continue;
      }
      const auto t = shadePosition(shade, toShade.map(p));
      if (!t || (*t < 0 && !shade.extendStart) || (*t > 1 && !shade.extendEnd)) {
        if (shade.background) {
          compositePixel(out, (y * out.width + x) * 3, *shade.background, 1, context);
        }

        continue;
      }
      const auto position = std::clamp(*t, 0.0, 1.0) * (shade.colors->size() - 1);
      const auto first = static_cast<std::size_t>(position), last = std::min(first + 1, shade.colors->size() - 1);
      Color color;
      for (unsigned c = 0; c < 3; ++c) {
        color[c] = static_cast<std::uint8_t>(
          std::lround((*shade.colors)[first][c] +
                      (position - first) * (double((*shade.colors)[last][c]) - (*shade.colors)[first][c])));
      }
      compositePixel(out, (y * out.width + x) * 3, color, 1, context);
    }
  }
}

Effects itemEffects(const Page &page, const Item &item) {
  auto effects = std::visit(
    [](const auto &value) {
      return value.effects;
    },
    item);
  if (const auto *placement = std::get_if<Placement>(&item); placement && page.images.at(placement->image).alpha) {
    // An image SMask overrides the current graphics-state soft mask. A path
    // clip still applies, as do the current constant alpha and blend mode.
    effects.mask.reset();
  }

  return effects;
}

bool needsDecoder(const Page &page, Budget &budget, std::size_t depth = 0) {
  if (depth >= budget.limits.maxDepth) {
    fail(ErrorCode::LIMIT, "PDF decoder preflight depth exceeded");
  }
  for (const auto &image : page.images) {
    budget.charge();
    if (image.encoding || (image.alpha && image.alpha->encoding)) {
      return true;
    }
  }
  std::set<const SoftMask *> checked;
  for (const auto &item : page.scene) {
    budget.charge();
    const auto effects = itemEffects(page, item);
    if (const auto *group = std::get_if<Group>(&item); group && needsDecoder(*group->page, budget, depth + 1)) {
      return true;
    }
    if (effects.mask && checked.insert(effects.mask.get()).second) {
      budget.allocate(sizeof(void *) * 6);
      if (needsDecoder(*effects.mask->page, budget, depth + 1)) {
        return true;
      }
    }
  }

  return false;
}

// A mark reads its clip mask only where it can paint. In particular,
// many small strokes can share a page-sized compound clipping path.
RasterBox maskBounds(const Image &image, const Matrix &device, const Item &item, Budget &budget) {
  const auto clip = std::visit([](const auto &mark) { return mark.clip; }, item);
  auto area = bounds(image, device, clip);
  const auto intersect = [&](RasterBox box) {
    return RasterBox{std::max(area.left, box.left), std::max(area.bottom, box.bottom),
                     std::min(area.right, box.right), std::min(area.top, box.top)};
  };
  if (const auto *placement = std::get_if<Placement>(&item)) {
    return intersect(bounds(image, device * placement->transform, {0, 0, 1, 1}));
  }
  Box extent{double(image.width), double(image.height), 0, 0};
  const auto include = [&](const auto &contours, const Matrix &transform) {
    for (const auto &contour : contours) {
      budget.charge(1 + contour.size());
      for (const auto point : contour) {
        const auto p = transform.map(point);
        extent.left = std::min(extent.left, p.x);
        extent.right = std::max(extent.right, p.x);
        extent.bottom = std::min(extent.bottom, p.y);
        extent.top = std::max(extent.top, p.y);
      }
    }
  };
  const auto expand = [&](double width, double miter, const Matrix &pen) {
    // Include square caps, joins, and the one-device-pixel hairline.
    const auto radius = std::max(2.0, miter) * 0.5;
    const auto dx = width ? radius * width * std::hypot(pen.a, pen.c) : radius;
    const auto dy = width ? radius * width * std::hypot(pen.b, pen.d) : radius;
    extent.left -= dx;
    extent.right += dx;
    extent.bottom -= dy;
    extent.top += dy;
  };
  if (const auto *shape = std::get_if<Shape>(&item)) {
    const auto pen = device * shape->pen;
    include(shape->contours, pen);
    if (shape->stroke) {
      expand(shape->lineWidth, shape->miterLimit, pen);
    }
  } else if (const auto *run = std::get_if<GlyphRun>(&item)) {
    for (const auto &letter : run->letters) {
      include(letter.outline->contours, device * letter.transform);
    }
    if (run->mode == 1 || run->mode == 2) {
      expand(run->lineWidth, run->miterLimit, device);
    }
  } else {
    return area;
  }
  // Round outward by one more pixel for composed matrix rounding.
  return intersect(bounds(image, Matrix{}, {extent.left - 1, extent.bottom - 1, extent.right + 1, extent.top + 1}));
}

void paintPage(Image &output, const Page &page, const Matrix &device, std::span<const std::uint8_t> source,
               const DecodeImage &decode, Budget &budget, std::size_t &remainingSamples, std::size_t depth,
               std::span<std::uint8_t> outputAlpha = {}) {
  if (depth >= budget.limits.maxDepth) {
    fail(ErrorCode::LIMIT, "PDF soft mask render depth exceeded");
  }
  const Charge charge = [&](std::size_t work, std::size_t storage) {
    budget.charge(work);
    budget.allocate(storage);
  };
  // Only one composed mask and RGB scratch raster are retained per nesting
  // level. Adjacent objects with the same clip and mask reuse the result.
  std::vector<std::uint8_t> mask;
  Image scratch, groupScratch;
  std::vector<std::uint8_t> groupCoverage;
  const Clip *lastPath{};
  const SoftMask *lastMask{};
  bool initialized{};
  RasterBox lastArea;
  std::size_t sharedEnd{};
  bool individualBounds{};
  RasterBox sharedArea;
  for (std::size_t i = 0; i < page.scene.size(); ++i) {
    cancelled(budget.stop);
    const auto &item = page.scene[i];
    const auto effects = itemEffects(page, item);
    if (effects.path || effects.mask) {
      // Retain a common mask for consecutive marks in the same graphics
      // state. Per-mark bounds would repeatedly rasterize the entire path.
      if (i >= sharedEnd) {
        sharedEnd = i + 1;
        const auto clipArea = [&](const Item &mark) {
          return bounds(output, device, std::visit([](const auto &v) { return v.clip; }, mark));
        };
        sharedArea = clipArea(item);
        while (sharedEnd < page.scene.size()) {
          budget.charge();
          const auto &next = page.scene[sharedEnd];
          const auto other = itemEffects(page, next);
          if (other.path != effects.path || other.mask != effects.mask || clipArea(next) != sharedArea) {
            break;
          }
          ++sharedEnd;
        }
        // A path mask requires at least initialization, clearing and
        // composition. A full-area pass may already exceed the remaining
        // work even though the individual marks are small.
        constexpr std::size_t MIN_MASK_PASSES = 3;
        const auto pixels = (sharedArea.right - sharedArea.left) * (sharedArea.top - sharedArea.bottom);
        const auto remaining = budget.limits.maxWorkUnits - budget.work;
        individualBounds = !effects.mask && (sharedEnd == i + 1 || pixels > remaining / MIN_MASK_PASSES);
      }
      const auto area = individualBounds ? maskBounds(output, device, item, budget) : sharedArea;
      const auto eachPixel = [&](const auto &action) {
        for (auto y = area.bottom; y < area.top; ++y) {
          budget.charge(area.right >= area.left ? area.right - area.left : 0);
          for (auto x = area.left; x < area.right; ++x) {
            action(y * output.width + x);
          }
        }
      };
      if (!initialized || lastPath != effects.path.get() || lastMask != effects.mask.get() || lastArea != area) {
        const auto count = output.width * output.height;
        if (mask.empty()) {
          budget.allocate(count);
          mask.resize(count);
          budget.allocate(output.pixels.size());
          scratch = {output.width, output.height, std::vector<std::uint8_t>(output.pixels.size())};
        }
        eachPixel([&](std::size_t n) {
          mask[n] = 255;
        });
        std::size_t clipDepth{};
        for (auto path = effects.path; path; path = path->previous) {
          if (++clipDepth > budget.limits.maxDepth) {
            fail(ErrorCode::LIMIT, "PDF clipping path depth exceeded");
          }
          eachPixel([&](std::size_t n) {
            scratch.pixels[n * 3] = 0;
            scratch.pixels[n * 3 + 1] = 0;
            scratch.pixels[n * 3 + 2] = 0;
          });
          Shape clip;
          // The target applies the exact rectangular clip. Limit the path mask
          // to whole pixels here so a fractional edge is not multiplied twice.
          // The device transform contains only scaling and quarter turns.
          const auto toPage = inverse(device);
          const auto p = toPage.map({double(area.left), double(area.bottom)});
          const auto q = toPage.map({double(area.right), double(area.top)});
          clip.clip = {std::min(p.x, q.x), std::min(p.y, q.y), std::max(p.x, q.x), std::max(p.y, q.y)};
          budget.allocate(path->contours.size() * sizeof(Contour));
          for (const auto &contour : path->contours) {
            budget.allocate(contour.size() * sizeof(Point));
          }
          clip.contours = path->contours;
          clip.evenOdd = path->evenOdd;
          clip.color = {255, 255, 255};
          paintShape(scratch, clip, device, charge);
          eachPixel([&](std::size_t n) {
            mask[n] = static_cast<std::uint8_t>((unsigned(mask[n]) * scratch.pixels[n * 3] + 127) / 255);
          });
        }
        if (effects.mask) {
          const auto &soft = *effects.mask;
          eachPixel([&](std::size_t n) {
            std::copy(soft.backdrop.begin(), soft.backdrop.end(), scratch.pixels.begin() + n * 3);
          });
          paintPage(scratch, *soft.page, device, source, decode, budget, remainingSamples, depth + 1);
          eachPixel([&](std::size_t n) {
            const auto offset = n * 3;
            const auto luminosity =
              .30 * scratch.pixels[offset] + .59 * scratch.pixels[offset + 1] + .11 * scratch.pixels[offset + 2];
            mask[n] = static_cast<std::uint8_t>(std::lround(mask[n] * luminosity / 255));
          });
        }
        lastArea = area;
        lastPath = effects.path.get();
        lastMask = effects.mask.get();
        initialized = true;
      }
    }
    PaintContext context{effects.path || effects.mask ? std::span<const std::uint8_t>(mask)
                                                      : std::span<const std::uint8_t>{},
                         effects.alpha, effects.multiply, outputAlpha};
    if (const auto *shape = std::get_if<Shape>(&item)) {
      paintShape(output, *shape, device, charge, context);
    } else if (const auto *run = std::get_if<GlyphRun>(&item)) {
      paintText(output, *run, device, charge, context);
    } else if (const auto *placement = std::get_if<Placement>(&item)) {
      paintImage(output, *placement, page.images.at(placement->image), device, source, decode, budget, remainingSamples,
                 context);
    } else if (const auto *shade = std::get_if<Shading>(&item)) {
      paintShading(output, *shade, device, budget, context);
    } else {
      const auto &group = std::get<Group>(item);
      const auto count = output.width * output.height;
      if (groupCoverage.empty()) {
        budget.allocate(count + output.pixels.size());
        groupCoverage.resize(count);
        groupScratch = {output.width, output.height, std::vector<std::uint8_t>(output.pixels.size())};
      }
      budget.charge(count);
      std::fill(groupCoverage.begin(), groupCoverage.end(), std::uint8_t{0});
      std::copy(output.pixels.begin(), output.pixels.end(), groupScratch.pixels.begin());
      paintPage(groupScratch, *group.page, device, source, decode, budget, remainingSamples, depth + 1, groupCoverage);
      const auto area = bounds(output, device, group.clip);
      for (auto y = area.bottom; y < area.top; ++y) {
        budget.charge(area.right - area.left);
        for (auto x = area.left; x < area.right; ++x) {
          const auto pixel = y * output.width + x, offset = pixel * 3;
          const auto alpha = groupCoverage[pixel] / 255.0;
          if (!alpha) {
            continue;
          }
          Color color;
          for (unsigned c = 0; c < 3; ++c) {
            // Recover the group's source color from its result over this
            // backdrop, then apply the outside graphics state exactly once.
            color[c] = static_cast<std::uint8_t>(std::lround(std::clamp(
              (groupScratch.pixels[offset + c] - (1 - alpha) * output.pixels[offset + c]) / alpha, 0.0, 255.0)));
          }
          compositePixel(output, offset, color, alpha, context);
        }
      }
    }
  }
}
} // namespace

Image render(const Page &page, unsigned rotation, std::span<const std::uint8_t> source, std::size_t width,
             std::size_t height, const Limits &limits, const DecodeImage &decode, const AdmitPixels &admit,
             std::stop_token stop) {
  if (width > 2147483647 || height > 2147483647) {
    fail(ErrorCode::LIMIT, "PDF output dimensions exceed the implementation ceiling");
  }
  const auto bytes = byteCount(width, height, 3, limits.maxDecodedBytes);
  if (bytes / 3 > limits.maxWorkUnits) {
    fail(ErrorCode::LIMIT, "PDF raster work limit exceeded");
  }
  Budget preflight{limits, stop};
  if (!decode && needsDecoder(page, preflight)) {
    fail(ErrorCode::UNSUPPORTED, "PDF image requires an explicit decoder");
  }
  const auto device = toDevice(page.crop, rotation, double(width), double(height));
  for (const auto d : {device.a, device.b, device.c, device.d, device.e, device.f}) {
    if (!std::isfinite(d)) {
      fail(ErrorCode::LIMIT, "PDF output transform is unrepresentable");
    }
  }
  if (admit) {
    admit(bytes);
  }
  cancelled(stop);
  Image output{width, height, std::vector<std::uint8_t>(bytes, 255)};
  Budget budget{limits, stop};
  auto remainingSamples = limits.maxDecodedBytes;
  paintPage(output, page, device, source, decode, budget, remainingSamples, 0);
  cancelled(stop);

  return output;
}
} // namespace reader_pdf::detail
