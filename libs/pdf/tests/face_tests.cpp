// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "syntax.hpp"
#include <iostream>
#include <stdexcept>
using namespace reader_pdf;
using namespace reader_pdf::detail;

void check(bool value) {
  if (!value)
    throw std::runtime_error("face test failed");
}

Value namedValue(std::string name) {
  Value v;
  v.kind = Kind::NAME;
  v.text = std::move(name);
  return v;
}

int main() {
  Budget budget;
  Inflate inflate;
  Resources resources{budget,
                      inflate,
                      {},
                      [](const Value &v) -> const Value & {
                        return v;
                      },
                      [](const Value &) -> const Object & {
                        throw Error(ErrorCode::INVALID, "unexpected stream");
                      }};
  Dictionary font{{"Subtype", namedValue("Type1")}, {"BaseFont", namedValue("Helvetica")}};
  auto face = loadFace(resources, font);
  auto letter = face("A");
  check(letter.consumed == 1 && letter.utf8 == "A");
  font["Encoding"] = namedValue("WinAnsiEncoding");
  face = loadFace(resources, font);
  letter = face("A");
  check(letter.utf8 == "A");
  font["Encoding"] = namedValue("Unknown");
  bool unsupported = false;
  try {
    loadFace(resources, font);
  } catch (const Error &e) {
    unsupported = e.code() == ErrorCode::UNSUPPORTED;
  }
  check(unsupported);
  std::cout << "face tests passed\n";
}
