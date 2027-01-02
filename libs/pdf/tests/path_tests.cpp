// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "content.hpp"

#include <iostream>
#include <limits>

using namespace reader_pdf;
using namespace reader_pdf::detail;

namespace {
void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

struct Fixture {
  Path path;
  Style style;
  Scene scene;
  std::size_t work{}, bytes{};
  Charge charge = [&](std::size_t w, std::size_t b) {
    work += w;
    bytes += b;

    if (work > 2000000 || bytes > 4000000) {
      throw Error(ErrorCode::LIMIT, "test budget");
    }
  };

  Fixture() {
    style.clip = {0, 0, 20, 20};
  }

  bool op(std::string_view name, std::initializer_list<double> args = {}) {
    return pathOperator(name, args, path, style, scene, charge);
  }

  Image render(Matrix matrix = {1, 0, 0, -1, 0, 20}) {
    Image image{20, 20, std::vector<std::uint8_t>(20 * 20 * 3, 255)};

    for (const auto &item : scene) {
      paintShape(image, std::get<Shape>(item), matrix, charge);
    }

    return image;
  }
};

bool black(const Image &image, unsigned x, unsigned y) {
  return image.pixels[(y * image.width + x) * 3] == 0;
}

template <class F> void rejects(ErrorCode code, F call) {
  try {
    call();
  } catch (const Error &error) {
    check(error.code() == code, "Wrong path failure category");
    return;
  }

  throw std::runtime_error("Expected a path failure");
}

unsigned value(const Image &image, unsigned x, unsigned y, unsigned component = 0) {
  return image.pixels[(y * image.width + x) * 3 + component];
}

void tiledSpanCoverage() {
  const Color color{13, 69, 173};

  for (const auto start : {0.0, 0.25, 0.75, 15.0, 15.25, 15.75, 16.0, 16.25}) {
    for (const auto length : {0.125, 0.5, 1.0, 1.5, 15.0, 16.0, 16.5, 31.0, 48.25}) {
      const auto end = start + length;
      Shape shape;
      shape.color = color;
      shape.clip = {0, 0, 80, 4};
      shape.contours = {{{start, 0.25}, {end, 0.25}, {end, 1.75}, {start, 1.75}}};
      Image image{80, 4, std::vector<std::uint8_t>(80 * 4 * 3, 255)};

      paintShape(image, shape, Matrix{}, {});

      for (std::size_t y = 0; y < image.height; ++y) {
        for (std::size_t x = 0; x < image.width; ++x) {
          const auto horizontal = std::max(0.0, std::min(end, double(x) + 1) - std::max(start, double(x)));
          const auto alpha = (y < 2 ? 0.75 : 0.0) * horizontal;

          for (std::size_t c = 0; c < color.size(); ++c) {
            const auto expected = std::lround(255 + (double(color[c]) - 255) * alpha);

            check(image.pixels[(y * image.width + x) * 3 + c] == expected,
                  "A span endpoint or full tile changed fractional coverage");
          }
        }
      }
    }
  }
}

void denseStroke() {
  Contour outline;
  for (int i = 0; i <= 32; ++i) {
    outline.push_back({2 + i * 0.25, 4});
  }
  outline.push_back({10, 12});
  outline.push_back({2, 12});
  GlyphRun run;
  run.mode = 1;
  run.clip = {0, 0, 20, 20};
  run.lineWidth = 2;
  run.stroke = {0, 0, 0};
  run.strokeAlpha = 1;
  const auto draw = [&](Contour path) {
    run.letters = {{std::make_shared<const Glyph>(Glyph{1, {std::move(path)}}), Matrix{}}};
    Image image{20, 20, std::vector<std::uint8_t>(20 * 20 * 3, 255)};
    paintText(image, run, Matrix{}, {});
    return image;
  };
  const auto reference = draw({{2, 4}, {10, 4}, {10, 12}, {2, 12}});
  const auto dense = draw(outline);
  check(black(dense, 6, 4) && dense.pixels == reference.pixels, "Dense collinear stroke changed its coverage");
  outline[16].y = 7;
  const auto corner = draw(outline);
  check(corner.pixels != dense.pixels && value(corner, 6, 6) < value(dense, 6, 6), "Stroke simplification erased a corner");
}

void textCoverageReuse() {
  auto rectangle = std::make_shared<const Glyph>(
    Glyph{1, {{{0, 0}, {2, 0}, {2, 1.5}, {0, 1.5}}}});
  auto triangle = std::make_shared<const Glyph>(
    Glyph{1, {{{0, 0}, {1.5, 0}, {0, 1.5}}}});

  GlyphRun run;
  run.clip = {0, 0, 20, 20};
  run.fill = {13, 69, 173};
  run.letters = {{rectangle, {1, 0, 0, 1, 2.25, 3.25}},
                 {triangle, {1, 0, 0, 1, 2.75, 3.25}},
                 {rectangle, {1, 0, 0, 1, 8.25, 3.25}},
                 {triangle, {1, 0, 0, 1, 2.25, 9.25}}};

  for (const bool masked : {false, true}) {
    Image together{20, 20, std::vector<std::uint8_t>(20 * 20 * 3, 255)};
    auto separate = together;
    std::vector<std::uint8_t> mask(20 * 20, 127);
    PaintContext context;

    if (masked) {
      context.mask = mask;
      context.alpha = 0.75;
      context.multiply = true;
    }

    paintText(together, run, Matrix{}, {}, context);

    for (const auto &letter : run.letters) {
      auto single = run;
      single.letters = {letter};
      paintText(separate, single, Matrix{}, {}, context);
    }

    check(together.pixels == separate.pixels, "Reused glyph coverage leaked into another glyph or row");
  }

  std::size_t bytes{};
  Charge charge = [&](std::size_t, std::size_t storage) {
    bytes += storage;
  };
  Image raster{20, 20, std::vector<std::uint8_t>(20 * 20 * 3, 255)};
  run.letters.assign(1, {rectangle, {1, 0, 0, 1, 2.25, 3.25}});
  paintText(raster, run, Matrix{}, charge);

  const auto once = bytes;

  bytes = 0;
  const auto repeated = run.letters.front();

  run.letters.assign(200, repeated);
  paintText(raster, run, Matrix{}, charge);
  check(bytes == once, "Repeated glyphs paid for coverage buffers that already exist");
}

void coverageAndCompositing() {
  Fixture aligned;

  aligned.op("re", {2, 3, 4, 5});
  aligned.op("f");

  const auto solid = aligned.render(Matrix{});

  for (unsigned y = 0; y < 20; ++y) {
    for (unsigned x = 0; x < 20; ++x) {
      check(value(solid, x, y) == (x >= 2 && x < 6 && y >= 3 && y < 8 ? 0u : 255u),
            "Integral rectangle must keep exact RGB samples");
    }
  }

  Image wide{100000, 20, std::vector<std::uint8_t>(100000 * 20 * 3, 255)};
  const auto storageBefore = aligned.bytes;
  paintShape(wide, std::get<Shape>(aligned.scene.front()), Matrix{}, aligned.charge);
  check(aligned.bytes - storageBefore < 4096, "Coverage scratch must depend on touched columns, not full raster width");

  for (const auto stroke : {false, true}) {
    Fixture sparse;

    sparse.style.clip.right = 100000;

    if (stroke) {
      sparse.op("w", {1});
      sparse.op("m", {2.25, 2.25});
      sparse.op("l", {2.25, 4.25});
      sparse.op("m", {99996.25, 2.25});
      sparse.op("l", {99996.25, 4.25});
      sparse.op("S");
    } else {
      sparse.op("re", {1.25, 2.25, 1.5, 1.5});
      sparse.op("re", {99996.25, 2.25, 1.5, 1.5});
      sparse.op("f");
    }

    auto raster = wide;
    std::fill(raster.pixels.begin(), raster.pixels.end(), 255);
    const auto workBefore = sparse.work;
    const auto bytesBefore = sparse.bytes;

    paintShape(raster, std::get<Shape>(sparse.scene.front()), Matrix{}, sparse.charge);
    check(value(raster, 2, 3) < 255 && value(raster, 99996, 3) < 255 && value(raster, 50000, 3) == 255,
          "Distant contours must render without filling the empty gap");
    check(sparse.work - workBefore < 2000 && sparse.bytes - bytesBefore < 4096,
          "Sparse fill and stroke coverage must avoid bounding-box-wide scratch and traversal");
  }

  for (const auto stroke : {false, true}) {
    Fixture sparse;

    sparse.style.clip.top = 100000;

    if (stroke) {
      sparse.op("w", {1});
      sparse.op("m", {2.25, 2.25});
      sparse.op("l", {2.25, 4.25});
      sparse.op("m", {2.25, 99996.25});
      sparse.op("l", {2.25, 99998.25});
      sparse.op("S");
    } else {
      sparse.op("re", {2.25, 1.25, 1.5, 1.5});
      sparse.op("re", {2.25, 99996.25, 1.5, 1.5});
      sparse.op("f");
    }

    Image raster{20, 100000, std::vector<std::uint8_t>(20 * 100000 * 3, 255)};
    const auto workBefore = sparse.work;
    const auto bytesBefore = sparse.bytes;

    paintShape(raster, std::get<Shape>(sparse.scene.front()), Matrix{}, sparse.charge);
    check(value(raster, 2, 2) < 255 && value(raster, 2, 99997) < 255 && value(raster, 2, 50000) == 255,
          "Vertically separated contours must keep the empty gap");
    check(sparse.work - workBefore < 2000 && sparse.bytes - bytesBefore < 4096,
          "Distant contours must skip untouched rows");
  }

  Fixture fractional;

  fractional.op("re", {2.25, 3.25, 1.5, 1.5});
  fractional.op("f");

  const auto square = fractional.render(Matrix{});

  check(value(square, 2, 3) == 112 && value(square, 3, 4) == 112 && value(square, 1, 3) == 255,
        "Fractional rectangle must integrate horizontal and vertical coverage");

  for (const auto size : {0.01, 0.05, 0.1}) {
    Fixture thin;

    thin.op("re", {5.2, 7.2, 1, size});
    thin.op("f");

    const auto strip = thin.render(Matrix{});
    const auto expected = static_cast<unsigned>(std::lround(255 * (1 - 0.8 * size)));

    check(value(strip, 5, 7) == expected, "A thin band between vertical samples must retain its area");
  }

  Fixture tiny;

  tiny.op("re", {2.2, 3.2, 0.1, 0.1});
  tiny.op("f");
  check(value(tiny.render(Matrix{}), 2, 3) == 252, "A tiny shape must contribute partial coverage");

  Fixture triangle;

  triangle.op("m", {2, 2});
  triangle.op("l", {4, 2});
  triangle.op("l", {2, 4});
  triangle.op("f");

  const auto diagonal = triangle.render(Matrix{});

  check(value(diagonal, 2, 2) == 0 && value(diagonal, 3, 2) == 128 && value(diagonal, 3, 3) == 255,
        "Diagonal edges must produce intermediate coverage");

  for (const auto rule : {"f", "f*"}) {
    Fixture hole;

    hole.op("re", {1.25, 1.25, 8.5, 8.5});
    hole.op("re", {3.25, 6.75, 3.5, -3.5});
    hole.op(rule);

    const auto image = hole.render(Matrix{});

    check(value(image, 4, 4) == 255 && value(image, 3, 4) == 191 && value(image, 2, 4) == 0,
          "Antialiasing must preserve holes and their fractional edges");
  }

  Fixture clipping;

  clipping.op("re", {4.25, 2, 0.5, 10});
  clipping.op("W");
  clipping.op("n");
  clipping.op("re", {0, 0, 20, 20});
  clipping.op("f");
  check(value(clipping.render(Matrix{}), 4, 5) == 128, "Fractional clipping must contribute coverage");

  Fixture color;

  color.op("re", {2, 2, 0.5, 1});
  color.op("f");

  auto shape = std::get<Shape>(color.scene.front());
  shape.color = {50, 100, 200};
  Image background{20, 20, std::vector<std::uint8_t>(1200)};

  for (std::size_t offset = 0; offset < background.pixels.size(); offset += 3) {
    background.pixels[offset] = 200;
    background.pixels[offset + 1] = 150;
    background.pixels[offset + 2] = 50;
  }

  paintShape(background, shape, Matrix{}, color.charge);
  check(value(background, 2, 2) == 125 && value(background, 2, 2, 1) == 125 && value(background, 2, 2, 2) == 125,
        "Coverage must blend each component against the existing page color");

  Fixture once, twice;

  for (auto *fixture : {&once, &twice}) {
    fixture->op("w", {1});
    fixture->op("m", {2.25, 4.25});
    fixture->op("l", {12.25, 4.25});

    if (fixture == &twice) {
      fixture->op("l", {2.25, 4.25});
    }

    fixture->op("S");
  }

  check(once.render(Matrix{}).pixels == twice.render(Matrix{}).pixels,
        "Overlapping pieces of one stroke must be blended as one union");
}

void fillsAndTransforms() {
  Fixture f;

  check(!f.op("q"), "Unknown operators must be delegated");
  f.op("re", {2, 3, 4, 5});
  f.op("f");

  const auto image = f.render();

  check(black(image, 3, 13) && !black(image, 3, 3), "PDF y axis or fill rectangle mismatch");
  check(f.path.contours.empty() && f.scene.size() == 1, "Painting must consume the path");

  Fixture rotated;

  rotated.op("cm", {1, 0, 0, 1, 2, 3});
  rotated.op("re", {0, 0, 4, 5});
  rotated.op("F");

  const auto rotatedImage = rotated.render({0, 1, 1, 0, 0, 0});

  check(black(rotatedImage, 4, 3) && !black(rotatedImage, 2, 3), "Rotation or CTM translation mismatch");

  for (const auto op : {"f", "f*"}) {
    Fixture hole;

    hole.op("re", {1, 1, 18, 18});
    hole.op("re", {5, 5, 10, 10});
    hole.op(op);

    const auto raster = hole.render();

    check(black(raster, 2, 2), "Outer contour is missing");
    check(black(raster, 10, 10) == (std::string_view(op) == "f"), "Winding/even-odd mismatch");
  }

  Fixture reverse;

  reverse.op("re", {1, 1, 18, 18});
  reverse.op("re", {5, 15, 10, -10});
  reverse.op("f");
  check(!black(reverse.render(), 10, 10), "Nonzero winding must respect opposite contours");

  Fixture glyph;
  Shape shape;

  shape.contours = {{{2, 2}, {18, 2}, {10, 18}}, {{8, 6}, {10, 10}, {12, 6}}};
  shape.clip = glyph.style.clip;
  glyph.scene.emplace_back(shape);
  check(black(glyph.render(), 10, 16), "Glyph-style contour fill must use paintShape");
}

void curvesAndClipping() {
  Fixture f;

  f.op("m", {2, 2});
  f.op("c", {2, 18, 18, 18, 18, 2});
  f.op("v", {17, 1, 16, 2});
  f.op("y", {14, 3, 12, 2});
  f.op("h");
  f.op("f");
  check(black(f.render(), 10, 10), "Cubic contour was not filled");

  for (const auto clipping : {"W", "W*"}) {
    Fixture clip;

    clip.op("re", {5, 5, 5, 5});
    clip.op(clipping);
    clip.op("n");
    clip.op("re", {-1000000, -1000000, 2000000, 2000000});
    clip.op("f");

    const auto image = clip.render();

    check(black(image, 7, 12) && !black(image, 4, 12) && !black(image, 7, 9), "Rectangular clip mismatch");
    check(clip.work < 1000, "Off-page fill traversal must be bounded by raster");
  }

  Fixture delayed;

  delayed.op("re", {5, 5, 5, 5});
  delayed.op("W");
  delayed.op("S");
  check(std::get<Shape>(delayed.scene.front()).clip.left == 0 && delayed.style.clip.left == 5,
        "Clip must be applied after the current painting operation");

  Fixture unsupportedClip;

  unsupportedClip.op("m", {1, 1});
  unsupportedClip.op("l", {4, 2});
  unsupportedClip.op("l", {2, 4});
  unsupportedClip.op("W");
  unsupportedClip.op("n");
  check(unsupportedClip.style.effects.path != nullptr, "General clip was not retained");
}

void strokesAndColors() {
  for (unsigned cap = 0; cap <= 2; ++cap) {
    Fixture f;

    f.op("w", {4});
    f.op("J", {static_cast<double>(cap)});
    f.op("m", {5, 10});
    f.op("l", {15, 10});
    f.op("S");

    const auto image = f.render();

    check(black(image, 10, 10), "Stroke body missing");
    check((value(image, 3, 10) < 255) == (cap != 0), "Line cap mismatch");
    check(!black(image, 10, 6), "Stroke width mismatch");
  }

  for (unsigned join = 0; join <= 2; ++join) {
    Fixture f;

    f.op("w", {4});
    f.op("j", {static_cast<double>(join)});
    f.op("M", {2});
    f.op("m", {4, 4});
    f.op("l", {10, 4});
    f.op("l", {10, 16});
    f.op("s");
    check(black(f.render(), 8, 16), "Closed stroke join is missing");
  }

  for (const auto limit : {1.0, 10.0}) {
    Fixture miter;

    miter.op("w", {4});
    miter.op("M", {limit});
    miter.op("m", {4, 4});
    miter.op("l", {10, 4});
    miter.op("l", {10, 16});
    miter.op("S");
    check(black(miter.render(), 11, 17) == (limit > 1), "Miter limit must fall back to bevel");
  }

  Fixture implicitClose, duplicateClose;

  for (auto *closed : {&implicitClose, &duplicateClose}) {
    closed->op("w", {4});
    closed->op("m", {4, 4});
    closed->op("l", {14, 4});

    if (closed == &duplicateClose) {
      closed->op("l", {14, 4});
    }

    closed->op("l", {14, 14});
    closed->op("l", {4, 14});

    if (closed == &duplicateClose) {
      closed->op("l", {4, 4});
    }

    closed->op("h");
    closed->op("S");
  }

  check(implicitClose.render().pixels == duplicateClose.render().pixels,
        "Duplicate vertices must preserve closed stroke joins");

  Fixture degenerate;

  degenerate.op("w", {4});
  degenerate.op("J", {1});
  degenerate.op("m", {10, 10});
  degenerate.op("l", {10, 10});
  degenerate.op("S");
  check(black(degenerate.render(), 10, 10), "Zero-length round cap must paint a disk");

  for (const auto op : {"B", "B*", "b", "b*"}) {
    Fixture f;

    f.op("re", {4, 4, 10, 10});
    f.op(op);
    check(f.scene.size() == 2 && !std::get<Shape>(f.scene[0]).stroke && std::get<Shape>(f.scene[1]).stroke,
          "Combined paint must emit fill before stroke");
  }

  Fixture f;

  f.op("rg", {1, 0.5, 0});
  check(f.style.fill == Color{255, 128, 0}, "RGB mismatch");
  f.op("RG", {0, 1, 0});
  check(f.style.stroke == Color{0, 255, 0}, "Stroke RGB mismatch");
  f.op("g", {0.5});
  check(f.style.fill == Color{128, 128, 128}, "Gray mismatch");
  f.op("G", {0});
  f.op("k", {0, 1, 1, 0});
  check(f.style.fill == Color{238, 29, 35}, "CMYK mismatch");
  f.op("K", {0, 0, 0, 1});
  check(f.style.stroke == Color{35, 31, 32}, "Stroke CMYK mismatch");
  f.op("k", {0.25, 0, 0, 0});
  check(f.style.fill == Color{181, 231, 251}, "CMYK interpolation mismatch");
  f.op("k", {1, 1, 1, 1});
  check(f.style.fill == Color{0, 0, 0}, "Rich black mismatch");

  Fixture afterClose;

  afterClose.op("re", {4, 4, 4, 4});
  afterClose.op("l", {16, 16});
  check(afterClose.path.contours.size() == 2 && afterClose.path.closed[0] && !afterClose.path.closed[1],
        "A segment after closepath must preserve the previous closed subpath");
  afterClose.op("S");
  check(value(afterClose.render(), 12, 7) < 255, "Segment after closepath must start at the initial point");

  Fixture hairline;

  hairline.op("w", {0});
  hairline.op("m", {10, 2});
  hairline.op("l", {10, 18});
  hairline.op("S");

  const auto hairlineImage = hairline.render({0.1, 0, 0, -1, 0, 20});

  check(value(hairlineImage, 0, 10) == 128 && value(hairlineImage, 1, 10) == 128,
        "Hairline must retain one device-pixel of coverage with unequal raster scales");

  Fixture scaledPen;
  scaledPen.op("cm", {2, 0, 0, 1, 0, 0});
  scaledPen.op("w", {2});
  scaledPen.op("re", {3, 5, 4, 10});
  scaledPen.op("S");
  const auto scaled = scaledPen.render();
  check(value(scaled, 4, 10) == 0 && value(scaled, 3, 10) == 255 && value(scaled, 10, 4) == 0 &&
          value(scaled, 10, 3) == 255, "Nonuniform pen must retain both axis widths");

  Fixture tinyNonuniform;

  tinyNonuniform.op("cm", {0.000000001, 0, 0, 0.0000000001, 0, 0});
  tinyNonuniform.op("w", {1000000000});
  tinyNonuniform.op("m", {0, 0});
  tinyNonuniform.op("l", {1000000000, 0});
  rejects(ErrorCode::UNSUPPORTED, [&] {
    tinyNonuniform.op("S");
  });

  Fixture shear;

  shear.op("cm", {1, 0, 1, 1, 0, 0});
  shear.op("w", {2});
  shear.op("m", {2, 4});
  shear.op("l", {12, 4});
  shear.op("S");
  const auto slanted = shear.render();
  check(black(slanted, 10, 15) && black(slanted, 10, 16) && value(slanted, 10, 14) == 255 &&
        value(slanted, 5, 16) < value(slanted, 5, 15), "Sheared pen or butt caps");

  Fixture singular;
  singular.op("cm", {1, 2, 1, 2, 0, 0});
  singular.op("re", {1, 1, 3, 3});
  rejects(ErrorCode::UNSUPPORTED, [&] { singular.op("S"); });
}

void errorsAndCancellation() {
  Fixture f;

  rejects(ErrorCode::INVALID, [&] {
    f.op("l", {1, 2});
  });
  rejects(ErrorCode::INVALID, [&] {
    f.op("re", {1});
  });
  rejects(ErrorCode::INVALID, [&] {
    f.op("w", {-1});
  });
  rejects(ErrorCode::INVALID, [&] {
    f.op("j", {0.5});
  });
  rejects(ErrorCode::INVALID, [&] {
    f.op("m", {std::numeric_limits<double>::infinity(), 0});
  });
  rejects(ErrorCode::LIMIT, [&] {
    f.op("m", {1e100, 0});
  });

  const Charge cancel = [](std::size_t, std::size_t) {
    throw Error(ErrorCode::CANCELLED, "test cancellation");
  };

  rejects(ErrorCode::CANCELLED, [&] {
    pathOperator("m", std::array{1.0, 1.0}, f.path, f.style, f.scene, cancel);
  });
  f.op("re", {0, 0, 20, 20});
  f.op("f");

  Image image{20, 20, std::vector<std::uint8_t>(1200, 255)};
  std::size_t calls{};
  const Charge midway = [&](std::size_t, std::size_t) {
    if (++calls == 30) {
      throw Error(ErrorCode::CANCELLED, "mid-raster cancellation");
    }
  };

  rejects(ErrorCode::CANCELLED, [&] {
    paintShape(image, std::get<Shape>(f.scene[0]), {1, 0, 0, -1, 0, 20}, midway);
  });
  check(calls == 30, "Raster cancellation was not checked cooperatively");
  check(f.work > 0 && f.bytes > 0, "Work and owned path storage must be charged");
}
} // namespace

int main() {
  try {
    tiledSpanCoverage();
    textCoverageReuse();
    denseStroke();
    coverageAndCompositing();
    fillsAndTransforms();
    curvesAndClipping();
    strokesAndColors();
    errorsAndCancellation();
    std::cout << "Passed PDF path, paint, clipping, limits and cancellation contracts.\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }

  return 0;
}
