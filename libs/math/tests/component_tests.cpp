// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <cstdlib>
#include <iostream>
#include <reader_math/reader_math.hpp>
#include <stop_token>
#include <string>
namespace subject = reader_math;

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
  check(subject::validateFormula("E=mc^{2}", 128, 32).has_value(), "valid grouped script");
  check(!subject::validateFormula("E=mc^{", 128, 32), "unterminated group");
  check(!subject::validateFormula("E=mc^", 128, 32), "missing exponent");
  check(!subject::validateFormula("E=mc^\\frac", 128, 32), "unsupported command");
  check(!subject::validateFormula("E=mc^{x^2}", 128, 32), "nested script rejected");
  std::string source = "E=mc^2";
  auto prepared = subject::prepareFormula(source, *font, *budget);
  check(prepared.has_value() && prepared->baseline > 0, "formula layout");
  auto plain = subject::prepareFormula("E=mc2", *font, *budget);
  check(plain.has_value() && prepared->extent.height > plain->extent.height, "script rises above baseline");
  subject::Options tiny;
  tiny.maxWidth = 1;
  check(!subject::prepareFormula("E=mc^2", *font, *budget, tiny), "width limit");
  std::stop_source stopPrepare;
  stopPrepare.request_stop();
  check(!subject::prepareFormula("E=mc^2", *font, *budget, {}, stopPrepare.get_token()), "preparation cancellation");
  portals::SourceBudgetOptions limitedOptions;
  limitedOptions.maxBytes = portals::SourceBudget::ROOT_METADATA_BYTES + 1;
  auto limited = portals::SourceBudget::create(limitedOptions);
  check(limited.has_value(), "small budget");
  check(!subject::prepareFormula("E=mc^2", *font, *limited), "budget rejection");
  source.clear();
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  auto image = prepared->scene.render(*raster, prepared->extent, {0, 0, 0});
  check(image.has_value(), "scene retains font and source");
  std::stop_source cancelled;
  cancelled.request_stop();
  check(!prepared->scene.render(*raster, prepared->extent, {0, 0, 0}, cancelled.get_token()), "render cancellation");
  std::cout << "component checks passed\n";
}
