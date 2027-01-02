// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "reader_pdf/pdf.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <variant>

namespace reader_pdf::detail {
using Color = std::array<std::uint8_t, 3>;

struct Point {
  double x{}, y{};
};

// PDF affine coordinates. A * B applies B first, then A.
struct Matrix {
  double a{1}, b{}, c{}, d{1}, e{}, f{};

  Point map(Point p) const {
    return {a * p.x + c * p.y + e, b * p.x + d * p.y + f};
  }

  Matrix operator*(Matrix m) const {
    return {a * m.a + c * m.b, b * m.a + d * m.b,     a * m.c + c * m.d,
            b * m.c + d * m.d, a * m.e + c * m.f + e, b * m.e + d * m.f + f};
  }
};

struct Box {
  double left{}, bottom{}, right{}, top{};
};

using Contour = std::vector<Point>;
struct Page;

struct Clip {
  std::shared_ptr<const Clip> previous;
  std::vector<Contour> contours;
  bool evenOdd{};
};

struct SoftMask {
  std::shared_ptr<const Page> page;
  Color backdrop{};
  bool luminosity{};
};

struct Effects {
  std::shared_ptr<const Clip> path;
  std::shared_ptr<const SoftMask> mask;
  bool multiply{};
  double alpha{1};
};

// Borrowed for a synchronous paint call. The rendering stack owns the mask.
struct PaintContext {
  std::span<const std::uint8_t> mask;
  double alpha{1};
  bool multiply{};
  std::span<std::uint8_t> accumulatedAlpha;
};

inline void compositePixel(Image &image, std::size_t offset, Color color, double coverage,
                           const PaintContext &context = {}) {
  if (context.alpha == 1 && context.mask.empty() && !context.multiply && context.accumulatedAlpha.empty()) {
    if (coverage == 1) {
      std::copy(color.begin(), color.end(), image.pixels.begin() + offset);
    } else {
      for (unsigned c = 0; c < 3; ++c) {
        const auto old = image.pixels[offset + c];
        image.pixels[offset + c] = static_cast<std::uint8_t>(std::lround(old + (double(color[c]) - old) * coverage));
      }
    }

    return;
  }
  const auto mask = context.mask.empty() ? 1.0 : context.mask[offset / 3] / 255.0;
  const auto alpha = std::clamp(coverage * context.alpha * mask, 0.0, 1.0);
  if (alpha == 0) {
    return;
  }
  if (alpha == 1 && !context.multiply) {
    if (!context.accumulatedAlpha.empty()) {
      context.accumulatedAlpha[offset / 3] = 255;
    }
    std::copy(color.begin(), color.end(), image.pixels.begin() + offset);
    return;
  }
  if (!context.accumulatedAlpha.empty()) {
    auto &old = context.accumulatedAlpha[offset / 3];
    old = static_cast<std::uint8_t>(std::lround(old + (255 - old) * alpha));
  }

  for (unsigned c = 0; c < 3; ++c) {
    const auto old = image.pixels[offset + c];
    const auto target = context.multiply ? old * color[c] / 255.0 : double(color[c]);
    image.pixels[offset + c] = static_cast<std::uint8_t>(std::lround(old + (target - old) * alpha));
  }
}

struct Style {
  Matrix ctm;
  Color fill{}, stroke{};
  double width{1};
  bool basicStructureOnly{};
  unsigned cap{}, join{};
  double miterLimit{10};
  Box clip;
  Effects effects;
  double strokeAlpha{1};
  std::vector<double> dash;
  double dashPhase{};
};

struct Shape {
  std::vector<Contour> contours;
  Color color{};
  Box clip;
  bool evenOdd{};
  bool stroke{};
  double lineWidth{1};
  Matrix pen;
  unsigned cap{}, join{};
  double miterLimit{10};
  std::vector<bool> closed;
  Effects effects;
  std::vector<double> dash;
  double dashPhase{};
};

struct Placement {
  std::size_t image{};
  Matrix transform;
  Box clip;
  Effects effects;
  Color stencilColor{};
};

struct Glyph;

struct PositionedGlyph {
  std::shared_ptr<const Glyph> outline;
  Matrix transform;
};

// Keep one immutable outline per used glyph. Repeating text stores only its
// positions, without expanding all contours at document-open time.
struct GlyphRun {
  Box clip;
  Color fill, stroke;
  double lineWidth{}, miterLimit{};
  unsigned mode{}, cap{}, join{};
  std::vector<PositionedGlyph> letters;
  Effects effects;
  double strokeAlpha{1};
};

struct Shading {
  Box clip;
  Matrix transform;
  std::array<double, 6> coordinates{};
  std::shared_ptr<const std::vector<Color>> colors;
  bool radial{};
  bool extendStart{}, extendEnd{};
  std::optional<Color> background;
  Effects effects;
};

struct Group {
  std::shared_ptr<const Page> page;
  Box clip;
  Effects effects;
};

using Item = std::variant<Shape, Placement, GlyphRun, Shading, Group>;
using Scene = std::vector<Item>;

// Synchronous calls charge cumulative work and logical storage, in that order.
using Charge = std::function<void(std::size_t, std::size_t)>;

struct Glyph {
  double advance{};              // Em units.
  std::vector<Contour> contours; // Closed quadratic outlines flattened in em units, y up.
};

struct FontSpec {
  std::string base;
  std::vector<std::uint8_t> truetype;
  std::vector<std::uint8_t> cff;
  std::map<unsigned, std::string> glyphNames;
  bool pdfEncoding{};
  bool basicProfile{};
  bool winAnsi{};
  bool identity{};
  bool bold{};
  bool italic{};
};

using Font = std::function<Glyph(std::uint32_t, const Charge &)>;
Font makeFont(FontSpec spec, const Charge &charge);

struct TextOperand {
  enum class Kind {
    NUMBER,
    STRING,
    NAME,
    ARRAY,
    DICTIONARY
  };
  Kind kind{};
  double number{};
  std::string text;
  std::vector<TextOperand> array;
};

struct Letter {
  std::shared_ptr<const Glyph> glyph;
  std::string utf8;
  std::size_t consumed{};
};

using Lookup = std::function<Letter(std::string_view, std::string_view)>;

struct TextStyle {
  std::string font;
  double size{}, spacing{}, wordSpacing{}, scale{1}, leading{}, rise{};
  unsigned mode{};
};

struct TextState {
  bool active{};
  Matrix line, matrix;
  std::shared_ptr<Clip> pendingClip;
};

bool textOperator(std::string_view op, std::span<const TextOperand> args, TextState &state, TextStyle &text,
                  const Style &style, const Lookup &lookup, Scene &scene, std::string &output, const Charge &charge);

struct Path {
  std::vector<Contour> contours;
  std::vector<bool> closed;
  bool clipping{};
  bool evenOddClip{};
};

bool pathOperator(std::string_view op, std::span<const double> args, Path &path, Style &style, Scene &scene,
                  const Charge &charge);
void paintText(Image &image, const GlyphRun &run, const Matrix &device, const Charge &charge,
               const PaintContext &context = {});
void paintShape(Image &image, const Shape &shape, const Matrix &toPixels, const Charge &charge,
                const PaintContext &context = {});
} // namespace reader_pdf::detail
