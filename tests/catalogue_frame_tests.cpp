// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "catalogue_frame.hpp"
#include <iostream>
#include <stdexcept>

namespace {
void check(bool value, const char *why) {
  if (!value)
    throw std::runtime_error(why);
}
} // namespace

int main() {
  try {
    reader::CatalogueFrame frame;
    auto page = std::make_shared<const reader::LibraryPage>();
    check(!frame.accepts(1, true, 10, false, page), "Unprepared catalogue accepted input");
    frame.prepare(1, true, 10, page);
    check(frame.accepts(1, true, 10, false, page), "Prepared OPDS page rejected input");
    check(frame.acceptsSelection(1, true, 10, false, page, 0), "Visible toolbar selection rejected");
    check(!frame.acceptsSelection(1, true, 10, false, page, 1), "Unpainted selection authorized toolbar action");
    check(!frame.acceptsSelection(1, true, 11, false, page, 0), "Unpainted revision authorized toolbar action");
    // DATA can replace rows while writer backpressure postpones the next render.
    check(!frame.accepts(1, true, 11, false, page), "Stale visible OPDS row authorized a new revision");
    check(!frame.accepts(1, true, 10, true, page), "Busy OPDS page accepted activation");
    check(!frame.accepts(1, false, 10, false, page), "Prepared OPDS row crossed into local mode");
    check(!frame.accepts(2, true, 10, false, page), "Prepared row crossed a book generation");
    frame.prepare(1, false, 10, page);
    check(frame.accepts(1, false, 99, false, page), "Same local owning page rejected input");
    const auto replacement = std::make_shared<const reader::LibraryPage>();
    check(!frame.accepts(1, false, 10, false, replacement), "Stale local rows authorized another page");
    const std::weak_ptr<const reader::LibraryPage> retained = page;
    page.reset();
    check(!retained.expired(), "Prepared page lifetime was not retained");
    frame.prepare(1, true, 11, replacement);
    check(retained.expired() && frame.accepts(1, true, 11, false, replacement),
          "New preparation did not replace identity");
    std::cout << "Catalogue frame identity and retained-page tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
