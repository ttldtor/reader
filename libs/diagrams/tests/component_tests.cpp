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
  const std::string_view mermaid = "flowchart LR\n A[Input] --> B[Process] --> C[Output]";
  check(subject::validateMermaid(mermaid, 256, 8).has_value(), "Mermaid LR syntax");
  auto mermaidHorizontal = subject::prepareMermaid(mermaid, *font, *budget);
  check(mermaidHorizontal.has_value(), "Mermaid LR layout");
  auto mermaidVertical = subject::prepareMermaid("graph TB\n A[Input] --> B[Process] --> C[Output]", *font, *budget);
  check(mermaidVertical.has_value() && mermaidVertical->extent.height > mermaidHorizontal->extent.height,
        "TB forces vertical layout");
  auto mermaidDown = subject::prepareMermaid("flowchart TD\n A --> B --> C", *font, *budget);
  check(mermaidDown.has_value() && mermaidDown->extent.height > mermaidHorizontal->extent.height,
        "TD forces vertical layout");
  check(subject::validateMermaid("graph LR\n A[\"Текст --> другой\"] --> B", 256, 8).has_value(),
        "quoted UTF-8 and arrow remain label text");
  check(subject::validateMermaid("graph LR\n A -->\n B --> C", 256, 8).has_value(), "multiline chain");
  for (const auto *bad :
       {"flowchart RL\n A --> B", "flowchart LR\n A --> B --> A", "flowchart LR\n A --> B\n A --> C",
        "flowchart LR\n A --> B & C", "flowchart LR\n A[Broken --> B", "flowchart LR\n A --> end",
        "flowchart LR\n A[кириллица] --> B", "flowchart LR\n A[&amp;] --> B", "flowchart LR\n A[<b>X</b>] --> B",
        "flowchart LR\n A((circle)) --> B", "flowchart LR\n A --> B; style A fill:red", "flowchart LR\n A -->"}) {
    check(!subject::validateMermaid(bad, 256, 8), "unsupported Mermaid accepted");
  }
  check(!subject::validateMermaid("flowchart LR\n A --> B --> C", 256, 2), "Mermaid node limit");
  check(!subject::validateMermaid(mermaid, 5, 8), "Mermaid byte limit");
  check(!subject::validateMermaid("flowchart LR\n A[\"\xC0\x80\"] --> B", 256, 8), "invalid UTF-8");
  std::string longMermaid = "flowchart TB\n";
  for (int i = 0; i < 44; ++i) {
    if (i != 0)
      longMermaid += " --> ";
    longMermaid += "N" + std::to_string(i) + "[x]";
  }
  subject::Options longOptions;
  longOptions.maxWidth = 180;
  check(subject::prepareMermaid(longMermaid, *font, *budget, longOptions).has_value(),
        "44-node Mermaid chain fits drawing command capacity");
  std::stop_source mermaidStop;
  mermaidStop.request_stop();
  check(!subject::prepareMermaid(mermaid, *font, *budget, {}, mermaidStop.get_token()), "Mermaid cancellation");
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
