// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <reader_math/reader_math.hpp>
#include <reader_plot_math/reader_plot_math.hpp>
#include <string>

namespace subject = reader_plot_math;

void check(bool value, const char *message) {
  if (!value) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

int main() {
  auto budget = portals::SourceBudget::create({.maxBytes = 16 * 1024 * 1024});
  check(budget.has_value(), "budget");
  auto font = portals::drawing::Font::builtinSerif(*budget);
  check(font.has_value(), "font");
  portals::RasterOptions ro;
  ro.budget = *budget;
  auto raster = portals::RasterContext::create(ro);
  check(raster.has_value(), "raster");
  reader_plots::Options options;
  options.maxWidth = 300;
  const portals::drawing::Color background{3, 5, 7};

  for (double fontHeight : {18.0, 24.0}) {
    options.fontHeight = fontHeight;
    for (auto kind : {reader_plots::Function::RECIPROCAL_QUADRATIC, reader_plots::Function::SINE}) {
      auto prepared = subject::prepareFunctionPlot({-6, 6, kind}, *font, *budget, options);
      check(prepared.has_value(), "prepared mathematical plot");
      auto image = prepared->scene.render(*raster, prepared->extent, background);
      check(image.has_value(), "composed raster");
      reader_math::Options math;
      math.fontHeight = options.fontHeight;
      math.maxWidth = options.maxWidth - 16;
      math.maxHeight = options.maxHeight - 16;
      math.foreground = options.foreground;
      const auto formulaSource = kind == reader_plots::Function::SINE ? R"(y=\sin(x))" : R"(y=\frac{1}{1+x^2})";
      auto label = reader_math::prepareFormula(formulaSource, *font, *budget, math);
      check(label.has_value(), "independent math label");
      auto expected = label->scene.render(*raster, label->extent, background);
      check(expected.has_value(), "independent label raster");
      const auto actualPixels = image->pixels(), expectedPixels = expected->pixels();

      for (int y = 0; y < label->extent.height; ++y) {
        const auto actualRow = static_cast<std::size_t>(y + 8) * image->stride() + 8 * 3;
        const auto expectedRow = static_cast<std::size_t>(y) * expected->stride();
        check(std::equal(expectedPixels.begin() + expectedRow,
                         expectedPixels.begin() + expectedRow + expected->stride(), actualPixels.begin() + actualRow),
              "plot header equals the actual math-component pixels");
      }

      portals::RasterOptions tight;
      tight.budget = *budget;
      const auto frameBytes = static_cast<std::size_t>(prepared->extent.width) * prepared->extent.height * 3;
      const auto titleBytes = static_cast<std::size_t>(label->extent.width) * label->extent.height * 3;
      tight.max_resource_bytes = frameBytes;
      tight.max_resident_bytes = frameBytes * 2 + titleBytes / 2;
      auto limited = portals::RasterContext::create(tight);
      check(limited.has_value(), "limited composition domain");
      auto denied = prepared->scene.render(*limited, prepared->extent, background);
      check(!denied && denied.error() == subject::Error::WOULD_BLOCK, "all simultaneous composition buffers admitted");
      check(limited->usage().resources == 0 && limited->usage().resident_bytes == 0,
            "failed composition releases temporaries");
      std::stop_source cancel;
      cancel.request_stop();
      auto stopped = prepared->scene.render(*raster, prepared->extent, background, cancel.get_token());
      check(!stopped && stopped.error() == subject::Error::CANCELLED, "composition cancellation");
      check(!prepared->scene.render(*raster, {prepared->extent.width + 1, prepared->extent.height}, background),
            "composition rejects a different extent");
    }
  }
  for (auto source : {"y=cos(x)", "y=tan(x)\nx=-3,3", "y=sqrt(x)\nx=-1,4", "y=abs(x)", "y=exp(x)\nx=-2,2",
                      "y=log(x)\nx=-1,4", "y=1/(x-0.125)\nx=-2,2"}) {
    auto spec = reader_plots::parsePlot(source);
    check(spec.has_value(), "expression title parsed");
    auto prepared = subject::prepareFunctionPlot(*spec, *font, *budget, options);
    check(prepared.has_value(), "expression title prepared at narrow width and live font24");
    check(prepared->scene.render(*raster, prepared->extent, background).has_value(), "expression title raster");
  }
  std::string caption = "Owned footer";
  options.caption = caption;
  auto owned = subject::prepareFunctionPlot({-6, 6, reader_plots::Function::SINE}, *font, *budget, options);
  check(owned.has_value(), "owned composition");
  caption.clear();
  caption.shrink_to_fit();
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);
  check(owned->scene.render(*raster, owned->extent, background).has_value(), "composition owns labels and font leases");
  subject::Scene empty;
  check(!empty.render(*raster, {300, 240}, background), "empty composition rejected");
  std::cout << "Plot/math composition checks passed\n";
}
