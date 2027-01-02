// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "syntax.hpp"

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
  if (!std::isfinite(det) || det == 0)
    fail(ErrorCode::LIMIT, "Invalid PDF device matrix");
  return {d / det, -b / det, -c / det, a / det, (c * f - d * e) / det, (b * e - a * f) / det};
}

std::size_t sample(double unit, std::size_t count) {
  // Avoid selecting the previous sample when inverse mapping places a pixel
  // center within floating-point roundoff of an exact texel boundary.
  const auto index = std::floor(unit * static_cast<double>(count) + 1e-10);
  return std::min(count - 1, static_cast<std::size_t>(index));
}

void paintImage(Image &out, const Placement &placement, const Scan &scan, const Matrix &device,
                std::span<const std::uint8_t> source, const DecodeImage &decode, Budget &budget,
                std::size_t &remainingSamples) {
  const auto &clip = placement.clip;
  if (clip.left >= clip.right || clip.bottom >= clip.top)
    return;
  const auto toPage = inverse(device);
  const auto toUnit = inverse(placement.transform) * toPage;
  auto samples = source.subspan(scan.offset, scan.length);
  std::vector<std::uint8_t> decoded;
  const auto count = byteCount(scan.width, scan.height, scan.components, budget.limits.maxDecodedBytes);
  if (scan.encoding) {
    // A full-size scan and its output have independent limits. Accumulate
    // decoded bytes across placements so repeated images still have a bound.
    if (count > remainingSamples) {
      fail(ErrorCode::LIMIT, "PDF decoded image budget exceeded");
    }
    remainingSamples -= count;
    decoded = decode(samples, *scan.encoding, scan.width, scan.height, scan.components, budget.stop);
    cancelled(budget.stop);
    if (decoded.size() != count)
      fail(ErrorCode::INVALID, "PDF decoder returned an unexpected sample count");
    samples = decoded;
  }
  for (std::size_t y = 0; y < out.height; ++y) {
    budget.charge(out.width);
    for (std::size_t x = 0; x < out.width; ++x) {
      const Point center{static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5};
      const auto p = toPage.map(center);
      if (!(p.x >= clip.left && p.x < clip.right && p.y >= clip.bottom && p.y < clip.top))
        continue;
      const auto uv = toUnit.map(center);
      if (!(uv.x >= 0 && uv.x < 1 && uv.y >= 0 && uv.y < 1))
        continue;
      const auto sx = sample(uv.x, scan.width);
      const auto sy = sample(1 - uv.y, scan.height);
      const auto offset = (sy * scan.width + sx) * scan.components;
      for (unsigned ch = 0; ch < 3; ++ch) {
        out.pixels[(y * out.width + x) * 3 + ch] = samples[offset + (scan.components == 1 ? 0 : ch)];
      }
    }
  }
}

void paintText(Image &image, const GlyphRun &run, const Matrix &device, const Charge &charge) {
  for (const auto &letter : run.letters) {
    Shape shape;
    shape.clip = run.clip;
    shape.cap = run.cap;
    shape.join = run.join;
    shape.lineWidth = run.lineWidth;
    shape.miterLimit = run.miterLimit;
    const auto &outlines = letter.outline->contours;
    charge(1, outlines.size() * (sizeof(Contour) + sizeof(bool)));
    shape.closed.assign(outlines.size(), true);
    shape.contours.reserve(outlines.size());
    for (const auto &source : outlines) {
      charge(source.size(), source.size() * sizeof(Point));
      auto &target = shape.contours.emplace_back();
      target.reserve(source.size());
      for (auto point : source) {
        target.push_back(letter.transform.map(point));
      }
    }
    if (run.mode != 1) {
      shape.color = run.fill;
      paintShape(image, shape, device, charge);
    }
    if (run.mode == 1 || run.mode == 2) {
      shape.stroke = true;
      shape.color = run.stroke;
      paintShape(image, shape, device, charge);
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
  if (bytes / 3 > limits.maxWorkUnits)
    fail(ErrorCode::LIMIT, "PDF raster work limit exceeded");
  if (!decode && std::any_of(page.images.begin(), page.images.end(), [](const Scan &image) {
        return image.encoding.has_value();
      })) {
    fail(ErrorCode::UNSUPPORTED, "PDF image requires an explicit decoder");
  }
  const auto device = toDevice(page.crop, rotation, static_cast<double>(width), static_cast<double>(height));
  for (double d : {device.a, device.b, device.c, device.d, device.e, device.f}) {
    if (!std::isfinite(d))
      fail(ErrorCode::LIMIT, "PDF output transform is unrepresentable");
  }
  if (admit)
    admit(bytes);
  cancelled(stop);
  Image output{width, height, std::vector<std::uint8_t>(bytes, 255)};
  Budget budget{limits, stop};
  auto remainingSamples = limits.maxDecodedBytes;
  const Charge charge = [&](std::size_t work, std::size_t storage) {
    budget.charge(work);
    budget.allocate(storage);
  };
  for (const auto &item : page.scene) {
    cancelled(stop);
    if (const auto *shape = std::get_if<Shape>(&item)) {
      paintShape(output, *shape, device, charge);
    } else if (const auto *run = std::get_if<GlyphRun>(&item)) {
      paintText(output, *run, device, charge);
    } else {
      const auto &placement = std::get<Placement>(item);
      paintImage(output, placement, page.images.at(placement.image), device, source, decode, budget, remainingSamples);
    }
  }
  cancelled(stop);
  return output;
}
} // namespace reader_pdf::detail
