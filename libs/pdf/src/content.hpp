// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "reader_pdf/pdf.hpp"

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

struct Style {
  Matrix ctm;
  Color fill{}, stroke{};
  double width{1};
  unsigned cap{}, join{};
  double miterLimit{10};
  Box clip;
};

using Contour = std::vector<Point>;

struct Shape {
  std::vector<Contour> contours;
  Color color{};
  Box clip;
  bool evenOdd{};
  bool stroke{};
  double lineWidth{1};
  unsigned cap{}, join{};
  double miterLimit{10};
  std::vector<bool> closed;
};

struct Placement {
  std::size_t image{};
  Matrix transform;
  Box clip;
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
};

using Item = std::variant<Shape, Placement, GlyphRun>;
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
    ARRAY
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
};

bool textOperator(std::string_view op, std::span<const TextOperand> args, TextState &state, TextStyle &text,
                  const Style &style, const Lookup &lookup, Scene &scene, std::string &output, const Charge &charge);

struct Path {
  std::vector<Contour> contours;
  std::vector<bool> closed;
  bool clipping{};
};

bool pathOperator(std::string_view op, std::span<const double> args, Path &path, Style &style, Scene &scene,
                  const Charge &charge);
void paintText(Image &image, const GlyphRun &run, const Matrix &device, const Charge &charge);
void paintShape(Image &image, const Shape &shape, const Matrix &toPixels, const Charge &charge);
} // namespace reader_pdf::detail
