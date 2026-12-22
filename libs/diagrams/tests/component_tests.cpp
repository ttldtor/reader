// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <cstdlib>
#include <iostream>
#include <reader_diagrams/reader_diagrams.hpp>
#include <stop_token>
#include <string>

namespace subject = reader_diagrams;

void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

int main() {
  auto budget = portals::SourceBudget::create();
  check(budget.has_value(), "budget");
  auto font = portals::drawing::Font::builtinSerif(*budget);
  check(font.has_value(), "font");
  portals::RasterOptions rasterOptions;
  rasterOptions.budget = *budget;
  auto raster = portals::RasterContext::create(rasterOptions);
  check(raster.has_value(), "raster context");
  check(subject::validateChain("Документ -> Разбор -> Чтение", 256, 8).has_value(), "valid chain");
  check(!subject::validateChain("A -> -> B", 256, 8), "empty node");
  check(!subject::validateChain("A -> B -> C", 256, 2), "node limit");
  check(!subject::validateChain("A\n -> B", 256, 8), "newline rejected");
  std::string source = "Документ -> Разбор -> Чтение";
  auto prepared = subject::prepareChain(source, *font, *budget);
  check(prepared.has_value(), "chain layout");
  subject::Options narrow;
  narrow.maxWidth = 180;
  auto vertical = subject::prepareChain(source, *font, *budget, narrow);
  check(vertical.has_value() && vertical->extent.height > prepared->extent.height, "vertical narrow fallback");
  subject::Options tiny;
  tiny.maxWidth = 1;
  check(!subject::prepareChain("A -> B -> C", *font, *budget, tiny), "width limit");
  std::stop_source stopPrepare;
  stopPrepare.request_stop();
  check(!subject::prepareChain("A -> B -> C", *font, *budget, {}, stopPrepare.get_token()), "preparation cancellation");
  portals::SourceBudgetOptions limitedOptions;
  limitedOptions.maxBytes = portals::SourceBudget::ROOT_METADATA_BYTES + 1;
  auto limited = portals::SourceBudget::create(limitedOptions);
  check(limited.has_value(), "small budget");
  check(!subject::prepareChain("A -> B -> C", *font, *limited), "budget rejection");
  source.clear();
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  auto image = prepared->scene.render(*raster, prepared->extent, {0, 0, 0});
  check(image.has_value(), "scene retains font and source");
  std::stop_source cancelled;
  cancelled.request_stop();
  auto stopped = prepared->scene.render(*raster, prepared->extent, {0, 0, 0}, cancelled.get_token());
  check(!stopped, "render cancellation");
  std::cout << "component checks passed\n";
}
