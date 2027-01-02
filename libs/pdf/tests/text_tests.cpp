// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "../src/content.hpp"
#include <cassert>
#include <cmath>
#include <iostream>
using namespace reader_pdf;
using namespace reader_pdf::detail;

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
    assert(font == "F1");
    Letter l;
    l.consumed = 1;
    l.utf8 = std::string(bytes.substr(0, 1));
    l.glyph.advance = .5;
    l.glyph.contours = {{{0, 0}, {1, 0}, {0, 1}}};
    return l;
  };
  auto op = [&](std::string_view name, std::initializer_list<TextOperand> args = {}) {
    return textOperator(name, args, state, text, style, lookup, scene, output, charge);
  };
  assert(op("Tf", {str("F1", TextOperand::Kind::NAME), num(10)}));
  assert(op("BT"));
  assert(op("Tm", {num(1), num(0), num(0), num(1), num(3), num(4)}));
  assert(op("Tj", {str("A")}));
  assert(output == "A" && scene.size() == 1);
  auto shape = std::get<Shape>(scene[0]);
  assert(shape.color == style.fill);
  assert(shape.contours[0][0].x == 16 && shape.contours[0][0].y == 28);
  assert(shape.contours[0][1].x == 36);
  assert(std::abs(state.matrix.e - 8) < 1e-9);
  assert(op("TL", {num(12)}));
  assert(op("T*"));
  assert(op("Tj", {str("B")}));
  assert(output == "A\nB");
  TextOperand array;
  array.kind = TextOperand::Kind::ARRAY;
  array.array = {str("C"), num(-300), str("D")};
  assert(op("TJ", {array}));
  assert(output == "A\nBC D");
  assert(op("Tr", {num(2)}));
  assert(op("Tj", {str("E")}));
  assert(scene.size() == 6);
  assert(std::get<Shape>(scene.back()).stroke && std::get<Shape>(scene.back()).color == style.stroke);
  assert(op("Tr", {num(3)}));
  auto count = scene.size();
  assert(op("Tj", {str("F")}));
  assert(scene.size() == count);
  bool unsupported = false;
  try {
    op("Tr", {num(4)});
  } catch (const Error &e) {
    unsupported = e.code() == ErrorCode::UNSUPPORTED;
  }
  assert(unsupported);
  assert(op("T*"));
  assert(op("ET"));
  assert(output.back() != '\n');
  assert(op("BT"));
  assert(op("Tj", {str("G")}));
  assert(output.ends_with("\nG"));
  assert(op("ET"));
  assert(!op("unknown"));
  assert(charged > 0);
  bool bad = false;
  try {
    op("Tj", {str("X")});
  } catch (const Error &e) {
    bad = e.code() == ErrorCode::INVALID;
  }
  assert(bad);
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
  assert(limited && limitedScene.empty() && limitedOutput.empty());
  limitedText.mode = 1;
  limitedStyle.ctm = {2, 0, 0, 2, 0, 0};
  textOperator("Tj", std::array{str("X")}, limitedState, limitedText, limitedStyle, lookup, limitedScene, limitedOutput,
               charge);
  assert(std::get<Shape>(limitedScene.back()).lineWidth == 2);
  limitedScene.clear();
  limitedStyle.ctm.c = 1;
  unsupported = false;
  try {
    textOperator("Tj", std::array{str("X")}, limitedState, limitedText, limitedStyle, lookup, limitedScene,
                 limitedOutput, charge);
  } catch (const Error &e) {
    unsupported = e.code() == ErrorCode::UNSUPPORTED;
  }
  assert(unsupported && limitedScene.empty());
  limitedStyle.ctm = {};
  Lookup badPoint = [](std::string_view, std::string_view) {
    Letter letter;
    letter.consumed = 1;
    letter.glyph.contours = {{{INFINITY, 0}}};
    return letter;
  };
  bad = false;
  try {
    textOperator("Tj", std::array{str("X")}, limitedState, limitedText, limitedStyle, badPoint, limitedScene,
                 limitedOutput, charge);
  } catch (const Error &e) {
    bad = e.code() == ErrorCode::INVALID;
  }
  assert(bad && limitedScene.empty());
  std::cout << "text tests passed\n";
}
