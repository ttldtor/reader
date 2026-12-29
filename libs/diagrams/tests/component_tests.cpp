// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include "centering_cases.hpp"
#include "tree_cases.hpp"
#include <iostream>
#include <reader_diagrams/reader_diagrams.hpp>
#include <stop_token>
#include <string>
#include <vector>

namespace subject = reader_diagrams;

void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

// Infer borders from the produced raster, independently of the layout's padding
// and positioning constants. Text may move inside a node when centering is fixed.
void checkVerticalNodes(const portals::RasterImage &image, const std::vector<std::string> &labels,
                        const portals::drawing::Font &font, double fontHeight, portals::drawing::Color foreground,
                        portals::drawing::Color fill) {
  const auto pixels = image.pixels();
  const int width = image.extent().width;
  const int height = image.extent().height;
  std::vector<std::array<int, 3>> borders;

  const auto colorAt = [&](int x, int y, portals::drawing::Color color) {
    const auto at = (static_cast<std::size_t>(y) * width + x) * 3;

    return pixels[at] == color.red && pixels[at + 1] == color.green && pixels[at + 2] == color.blue;
  };

  for (int y = 0; y < height; ++y) {
    int start{}, run{}, best{}, left{};

    for (int x = 0; x < width; ++x) {
      if (colorAt(x, y, foreground)) {
        if (run == 0)
          start = x;

        if (++run > best) {
          best = run;
          left = start;
        }
      } else {
        run = 0;
      }
    }

    if (best * 4 > width * 3)
      borders.push_back({y, left, left + best});
  }

  check(borders.size() == labels.size() * 2, "every vertical node retains its top and bottom border");

  for (std::size_t i = 0; i < labels.size(); ++i) {
    const auto &top = borders[i * 2];
    const auto &bottom = borders[i * 2 + 1];
    int left = width, right{}, above = height, below{};

    check(top[1] == bottom[1] && top[2] == bottom[2] && top[0] < bottom[0], "paired node borders remain aligned");

    for (int y = top[0] + 1; y < bottom[0]; ++y) {
      for (int x = top[1] + 1; x < top[2] - 1; ++x) {
        if (!colorAt(x, y, fill)) {
          left = std::min(left, x);
          right = std::max(right, x + 1);
          above = std::min(above, y);
          below = std::max(below, y + 1);
        }
      }
    }

    const auto metrics = font.measure(labels[i], fontHeight);

    check(metrics.has_value() && left < right && above < below, "each node preserves visible measured label ink");
    check(std::abs((right - left) - (metrics->inkRight - metrics->inkLeft)) <= 4 &&
            std::abs((below - above) - (metrics->inkBottom - metrics->inkTop)) <= 4,
          "unequal labels retain full measured ink rather than clipped text");
    check(left > top[1] + 1 && right < top[2] - 1 && above > top[0] + 1 && below < bottom[0] - 1,
          "label keeps interior space on every side");
  }
}

void complexityMatrix(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  const std::array families{
    std::vector<std::string>{"I", "WWWW"}, std::vector<std::string>{"Input", "Process", "Output"},
    std::vector<std::string>{"Книга", "Read --> parse", "gyp", "HIT", "i", "Long document label"}};
  std::size_t combinations{};
  const auto initial = budget->usage().bytes;

  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                             portals::drawing::Font::builtinMono}) {
    auto font = factory(budget);

    check(font.has_value(), "diagram matrix face admission");

    for (const bool dark : {false, true}) {
      subject::Options options;

      options.fontHeight = 24;
      options.foreground = dark ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};
      options.fill = dark ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};

      for (const auto &labels : families) {
        std::string chain;

        for (std::size_t i = 0; i < labels.size(); ++i) {
          if (i)
            chain += " --> ";

          chain += "N" + std::to_string(i) + "[\"" + labels[i] + "\"]";
        }

        auto tb = subject::prepareMermaid("flowchart TB\n" + chain, *font, budget, options);
        auto td = subject::prepareMermaid("graph TD\n" + chain, *font, budget, options);

        check(tb.has_value() && td.has_value() && tb->extent == td->extent,
              "graph/flowchart and TD/TB preserve the same vertical geometry");

        auto vertical = tb->scene.render(raster, tb->extent, options.fill);
        auto alias = td->scene.render(raster, td->extent, options.fill);

        check(vertical.has_value() && alias.has_value() &&
                std::equal(vertical->pixels().begin(), vertical->pixels().end(), alias->pixels().begin()),
              "vertical aliases preserve exact label and connector pixels");
        checkVerticalNodes(*vertical, labels, *font, options.fontHeight, options.foreground, options.fill);

        for (const int width : {180, 300, 720}) {
          options.maxWidth = width;

          auto lr = subject::prepareMermaid("flowchart LR\n" + chain, *font, budget, options);

          if (tb->extent.width > width) {
            check(!lr && lr.error() == subject::Error::LIMIT, "overwide label fails explicitly instead of truncating");
          } else {
            check(lr.has_value() && lr->extent.width <= width, "chain fits its available width");

            auto image = lr->scene.render(raster, lr->extent, options.fill);

            check(image.has_value(), "matrix chain raster");

            if (lr->extent == tb->extent) {
              checkVerticalNodes(*image, labels, *font, options.fontHeight, options.foreground, options.fill);
            }
          }

          ++combinations;
        }

        options.maxWidth = 1200;
      }
    }
  }

  check(budget->usage().bytes == initial, "diagram matrix releases scenes, font leases and raster credits");
  std::cout << "diagram complexity matrix: " << combinations << " face/palette/label/width combinations\n";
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
  centering_tests::matrix(*budget, *raster);
  complexityMatrix(*budget, *raster);
  tree_tests::matrix(*budget, *raster);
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
       {"flowchart RL\n A --> B", "flowchart LR\n A --> B --> A",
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
