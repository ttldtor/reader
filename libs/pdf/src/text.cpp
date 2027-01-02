// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "content.hpp"

#include <limits>

namespace reader_pdf::detail {
namespace {
using Kind = TextOperand::Kind;

[[noreturn]] void invalid() {
  throw Error(ErrorCode::INVALID, "Invalid PDF text operator operands or state");
}

void require(bool condition) {
  if (!condition)
    invalid();
}

void arguments(std::span<const TextOperand> args, std::initializer_list<Kind> kinds) {
  require(args.size() == kinds.size());
  std::size_t i = 0;
  for (auto kind : kinds) {
    require(args[i].kind == kind);
    if (kind == Kind::NUMBER)
      require(std::isfinite(args[i].number));
    ++i;
  }
}

Matrix translate(double x, double y) {
  return {1, 0, 0, 1, x, y};
}

void finite(Matrix matrix) {
  require(std::isfinite(matrix.a) && std::isfinite(matrix.b) && std::isfinite(matrix.c) && std::isfinite(matrix.d) &&
          std::isfinite(matrix.e) && std::isfinite(matrix.f));
}

double strokeScale(const Matrix &matrix) {
  const double x = std::hypot(matrix.a, matrix.b);
  const double y = std::hypot(matrix.c, matrix.d);
  const double dot = matrix.a * matrix.c + matrix.b * matrix.d;
  require(std::isfinite(x) && std::isfinite(y) && std::isfinite(dot));
  const double tolerance = 1e-10 * (std::max)(x, y);
  if (!x || std::abs(x - y) > tolerance || std::abs(dot) > tolerance * x) {
    throw Error(ErrorCode::UNSUPPORTED, "Nonuniform PDF text stroke transform is unsupported");
  }
  return x;
}

void newline(std::string &output, const Charge &charge) {
  if (!output.empty() && output.back() != '\n') {
    charge(1, 1);
    output.push_back('\n');
  }
}

void moveLine(TextState &state, double x, double y, std::string &output, const Charge &charge) {
  state.line = state.line * translate(x, y);
  finite(state.line);
  state.matrix = state.line;
  if (y != 0)
    newline(output, charge);
}

void show(std::string_view bytes, TextState &state, const TextStyle &text, const Style &style, const Lookup &lookup,
          Scene &scene, std::string &output, const Charge &charge) {
  require(!text.font.empty());
  GlyphRun run;
  run.clip = style.clip;
  run.fill = style.fill;
  run.stroke = style.stroke;
  run.mode = text.mode;
  run.effects = style.effects;
  run.strokeAlpha = style.strokeAlpha;
  run.cap = style.cap;
  run.join = style.join;
  run.miterLimit = style.miterLimit;
  run.lineWidth = (text.mode == 1 || text.mode == 2) ? style.width * strokeScale(style.ctm) : style.width;
  require(std::isfinite(run.lineWidth));

  while (!bytes.empty()) {
    charge(1, 0);
    auto letter = lookup(text.font, bytes);
    require(letter.consumed > 0 && letter.consumed <= bytes.size());
    require(letter.glyph && std::isfinite(letter.glyph->advance));
    const bool word = letter.consumed == 1 && bytes.front() == ' ';
    Matrix glyphMatrix = style.ctm * state.matrix * Matrix{text.size * text.scale, 0, 0, text.size, 0, text.rise};
    finite(glyphMatrix);
    const auto nextMatrix =
      state.matrix *
      translate((letter.glyph->advance * text.size + text.spacing + (word ? text.wordSpacing : 0)) * text.scale, 0);
    finite(nextMatrix);
    if (text.mode == 7 && !state.pendingClip) {
      charge(1, sizeof(Clip) + 64);
      state.pendingClip = std::make_shared<Clip>();
    }
    if (text.mode != 3 && !letter.glyph->contours.empty()) {
      for (const auto &contour : letter.glyph->contours) {
        charge(contour.size(), 0);
        if (state.pendingClip) {
          charge(1, 2 * sizeof(Contour) + contour.size() * sizeof(Point));
          state.pendingClip->contours.emplace_back().reserve(contour.size());
        }
        for (const auto point : contour) {
          const auto mapped = glyphMatrix.map(point);
          require(std::isfinite(mapped.x) && std::isfinite(mapped.y));
          if (state.pendingClip) {
            state.pendingClip->contours.back().push_back(mapped);
          }
        }
      }
      if (!state.pendingClip) {
        charge(1, 2 * sizeof(PositionedGlyph));
        run.letters.push_back({std::move(letter.glyph), glyphMatrix});
      }
    }
    charge(letter.utf8.size(), letter.utf8.size());
    output += letter.utf8;
    state.matrix = nextMatrix;
    bytes.remove_prefix(letter.consumed);
  }
  if (!run.letters.empty()) {
    charge(1, 2 * sizeof(Item));
    scene.emplace_back(std::move(run));
  }
}
} // namespace

bool textOperator(std::string_view op, std::span<const TextOperand> args, TextState &state, TextStyle &text,
                  const Style &style, const Lookup &lookup, Scene &scene, std::string &output, const Charge &charge) {
  if (op == "BT") {
    arguments(args, {});
    require(!state.active);
    newline(output, charge);
    state.active = true;
    state.line = {};
    state.matrix = {};
  } else if (op == "ET") {
    arguments(args, {});
    require(state.active);
    state.active = false;
    if (!output.empty() && output.back() == '\n')
      output.pop_back();
  } else if (op == "Tf") {
    arguments(args, {Kind::NAME, Kind::NUMBER});
    charge(args[0].text.size(), args[0].text.size());
    text.font = args[0].text;
    text.size = args[1].number;
  } else if (op == "Tc" || op == "Tw" || op == "Tz" || op == "TL" || op == "Ts" || op == "Tr") {
    arguments(args, {Kind::NUMBER});
    const auto value = args[0].number;
    if (op == "Tc")
      text.spacing = value;
    else if (op == "Tw")
      text.wordSpacing = value;
    else if (op == "Tz")
      text.scale = value / 100;
    else if (op == "TL")
      text.leading = value;
    else if (op == "Ts")
      text.rise = value;
    else {
      require(value >= 0 && value <= 7 && std::floor(value) == value);
      if ((value >= 4 && (value != 7 || style.basicStructureOnly)) || (state.pendingClip && value != 7))
        throw Error(ErrorCode::UNSUPPORTED, "PDF text clipping is unsupported");
      text.mode = static_cast<unsigned>(value);
    }
  } else if (op == "Td" || op == "TD") {
    arguments(args, {Kind::NUMBER, Kind::NUMBER});
    require(state.active);
    if (op == "TD")
      text.leading = -args[1].number;
    moveLine(state, args[0].number, args[1].number, output, charge);
  } else if (op == "Tm") {
    arguments(args, {Kind::NUMBER, Kind::NUMBER, Kind::NUMBER, Kind::NUMBER, Kind::NUMBER, Kind::NUMBER});
    require(state.active);
    state.line = {args[0].number, args[1].number, args[2].number, args[3].number, args[4].number, args[5].number};
    state.matrix = state.line;
  } else if (op == "T*") {
    arguments(args, {});
    require(state.active);
    moveLine(state, 0, -text.leading, output, charge);
    newline(output, charge);
  } else if (op == "Tj" || op == "'" || op == "\"") {
    if (op == "\"")
      arguments(args, {Kind::NUMBER, Kind::NUMBER, Kind::STRING});
    else
      arguments(args, {Kind::STRING});
    require(state.active);
    if (op == "\"") {
      text.wordSpacing = args[0].number;
      text.spacing = args[1].number;
    }
    if (op != "Tj") {
      moveLine(state, 0, -text.leading, output, charge);
      newline(output, charge);
    }
    show(args.back().text, state, text, style, lookup, scene, output, charge);
  } else if (op == "TJ") {
    arguments(args, {Kind::ARRAY});
    require(state.active);
    for (const auto &part : args[0].array) {
      if (part.kind == Kind::STRING)
        show(part.text, state, text, style, lookup, scene, output, charge);
      else {
        require(part.kind == Kind::NUMBER && std::isfinite(part.number));
        state.matrix = state.matrix * translate(-part.number / 1000 * text.size * text.scale, 0);
        finite(state.matrix);
        if (part.number <= -250 && !output.empty() && output.back() != ' ' && output.back() != '\n') {
          charge(1, 1);
          output.push_back(' ');
        }
      }
    }
  } else
    return false;
  return true;
}
} // namespace reader_pdf::detail
