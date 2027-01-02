// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../src/content.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace reader_pdf;
using namespace reader_pdf::detail;

void check(bool value);

TextOperand num(double n) {
  TextOperand a;
  a.kind = TextOperand::Kind::NUMBER;
  a.number = n;
  return a;
}

TextOperand str(std::string s, TextOperand::Kind k = TextOperand::Kind::STRING) {
  TextOperand a;
  a.kind = k;
  a.text = std::move(s);
  return a;
}

void check(bool value) {
  if (!value)
    throw std::runtime_error("PDF text contract failed");
}

int main() {
  TextState state;
  TextStyle text;
  Style style;
  style.ctm = {2, 0, 0, 2, 10, 20};
  style.fill = {1, 2, 3};
  style.stroke = {4, 5, 6};
  Scene scene;
  std::string output;
  std::size_t charged = 0;
  Charge charge = [&](std::size_t work, std::size_t bytes) {
    charged += work + bytes;
  };
  Lookup lookup = [](std::string_view font, std::string_view bytes) {
    check(font == "F1");
    Letter l;
    l.consumed = 1;
    l.utf8 = std::string(bytes.substr(0, 1));
    l.glyph = std::make_shared<const Glyph>(Glyph{.5, {{{0, 0}, {1, 0}, {0, 1}}}});
    return l;
  };
  auto op = [&](std::string_view name, std::initializer_list<TextOperand> args = {}) {
    return textOperator(name, args, state, text, style, lookup, scene, output, charge);
  };
  check(op("Tf", {str("F1", TextOperand::Kind::NAME), num(10)}));
  check(op("BT"));
  check(op("Tm", {num(1), num(0), num(0), num(1), num(3), num(4)}));
  check(op("Tj", {str("A")}));
  check(output == "A" && scene.size() == 1);
  const auto &run = std::get<GlyphRun>(scene[0]);
  check(run.fill == style.fill);
  const auto matrix = run.letters.front().transform;
  check(matrix.map({0, 0}).x == 16 && matrix.map({0, 0}).y == 28);
  check(matrix.map({1, 0}).x == 36);
  check(std::abs(state.matrix.e - 8) < 1e-9);
  check(op("TL", {num(12)}));
  check(op("T*"));
  check(op("Tj", {str("B")}));
  check(output == "A\nB");
  TextOperand array;
  array.kind = TextOperand::Kind::ARRAY;
  array.array = {str("C"), num(-300), str("D")};
  check(op("TJ", {array}));
  check(output == "A\nBC D");
  check(op("Tr", {num(2)}));
  check(op("Tj", {str("E")}));
  check(scene.size() == 5);
  check(std::get<GlyphRun>(scene.back()).mode == 2 && std::get<GlyphRun>(scene.back()).stroke == style.stroke);
  check(op("Tr", {num(3)}));
  auto count = scene.size();
  check(op("Tj", {str("F")}));
  check(scene.size() == count);
  bool unsupported = false;
  try {
    op("Tr", {num(4)});
  } catch (const Error &e) {
    unsupported = e.code() == ErrorCode::UNSUPPORTED;
  }
  check(unsupported);
  check(op("T*"));
  check(op("ET"));
  check(output.back() != '\n');
  check(op("BT"));
  check(op("Tj", {str("G")}));
  check(output.ends_with("\nG"));
  check(op("ET"));
  check(!op("unknown"));
  check(charged > 0);
  bool bad = false;
  try {
    op("Tj", {str("X")});
  } catch (const Error &e) {
    bad = e.code() == ErrorCode::INVALID;
  }
  check(bad);
  TextState limitedState;
  TextStyle limitedText;
  Style limitedStyle;
  Scene limitedScene;
  std::string limitedOutput;
  limitedText.font = "F1";
  limitedText.size = 10;
  limitedState.active = true;
  Charge reject = [](std::size_t, std::size_t bytes) {
    if (bytes)
      throw Error(ErrorCode::LIMIT, "budget");
  };
  bool limited = false;
  try {
    textOperator("Tj", std::array{str("X")}, limitedState, limitedText, limitedStyle, lookup, limitedScene,
                 limitedOutput, reject);
  } catch (const Error &e) {
    limited = e.code() == ErrorCode::LIMIT;
  }
  check(limited && limitedScene.empty() && limitedOutput.empty());
  limitedText.mode = 1;
  limitedStyle.ctm = {2, 0, 0, 2, 0, 0};
  textOperator("Tj", std::array{str("X")}, limitedState, limitedText, limitedStyle, lookup, limitedScene, limitedOutput,
               charge);
  check(std::get<GlyphRun>(limitedScene.back()).lineWidth == 2);
  limitedScene.clear();
  limitedStyle.ctm.c = 1;
  unsupported = false;
  try {
    textOperator("Tj", std::array{str("X")}, limitedState, limitedText, limitedStyle, lookup, limitedScene,
                 limitedOutput, charge);
  } catch (const Error &e) {
    unsupported = e.code() == ErrorCode::UNSUPPORTED;
  }
  check(unsupported && limitedScene.empty());
  limitedStyle.ctm = {};
  Lookup badPoint = [](std::string_view, std::string_view) {
    Letter letter;
    letter.consumed = 1;
    letter.glyph = std::make_shared<const Glyph>(Glyph{0, {{{INFINITY, 0}}}});
    return letter;
  };
  bad = false;
  try {
    textOperator("Tj", std::array{str("X")}, limitedState, limitedText, limitedStyle, badPoint, limitedScene,
                 limitedOutput, charge);
  } catch (const Error &e) {
    bad = e.code() == ErrorCode::INVALID;
  }
  check(bad && limitedScene.empty());
  std::cout << "text tests passed\n";
}
