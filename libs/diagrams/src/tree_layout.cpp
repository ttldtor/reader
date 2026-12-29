// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "mermaid.hpp"
#include <algorithm>
#include <cmath>
#include <new>

namespace reader_diagrams::detail {
namespace {
constexpr double PAD = 8;
constexpr double GAP = 30;
constexpr double SIBLING_GAP = 16;
constexpr double BORDER = 1;
constexpr double ARROW = 5;
constexpr double OUTLINE_INDENT = 24;
constexpr std::size_t COMMANDS_PER_NODE = 8;

struct Item {
  portals::drawing::TextMetrics metrics{};
  double width{};
  double crossSpan{};
  double crossStart{};
  double x{};
  double y{};
  std::size_t depth{};
};

struct Workspace {
  std::array<Item, MAX_NODES> items{};
  std::array<std::size_t, MAX_NODES> order{};
  std::array<double, MAX_NODES> levelExtent{};
  std::array<double, MAX_NODES> levelStart{};
  double nodeHeight{};
  double width{};
  double height{};
  std::size_t levels{1};
  bool vertical{};
  bool outline{};
};

Error drawingError(portals::drawing::Error error) {
  using E = portals::drawing::Error;

  switch (error) {
  case E::WOULD_BLOCK:
    return Error::WOULD_BLOCK;
  case E::ALLOCATION_FAILURE:
    return Error::NO_MEMORY;
  case E::CANCELLED:
    return Error::CANCELLED;
  case E::RESOURCE_LIMIT:
    return Error::LIMIT;
  case E::UNSUPPORTED_GLYPH:
    return Error::UNSUPPORTED;
  default:
    return Error::DRAWING_FAILURE;
  }
}

std::expected<void, Error> measure(const Graph &graph, const portals::drawing::Font &font, const Options &options,
                                   Workspace &work, std::stop_token stop) {
  double maxInkHeight{};

  for (std::size_t i = 0; i < graph.nodeCount; ++i) {
    if (stop.stop_requested()) {
      return std::unexpected(Error::CANCELLED);
    }

    auto metrics = font.measure(graph.nodes[i].label, options.fontHeight);

    if (!metrics) {
      return std::unexpected(drawingError(metrics.error()));
    }

    auto &item = work.items[i];
    item.metrics = *metrics;
    item.width = std::ceil(std::max(metrics->advance, metrics->inkRight) - std::min(0.0, metrics->inkLeft) + PAD * 2);
    maxInkHeight = std::max(maxInkHeight, metrics->inkBottom - metrics->inkTop);
  }

  work.nodeHeight = std::ceil(std::max(options.fontHeight, maxInkHeight) + PAD * 2);

  // Breadth-first order is parent-first regardless of declaration order. Reversing
  // it gives a non-recursive postorder for subtree spans, bounded by MAX_NODES.
  work.order[0] = graph.root;
  std::size_t count = 1;

  for (std::size_t next = 0; next < count; ++next) {
    const auto parent = work.order[next];

    for (std::size_t e = 0; e < graph.edgeCount; ++e) {
      if (graph.edges[e].from == parent) {
        const auto child = graph.edges[e].to;
        work.items[child].depth = work.items[parent].depth + 1;
        work.levels = std::max(work.levels, work.items[child].depth + 1);
        work.order[count++] = child;
      }
    }
  }

  return {};
}

void layered(const Graph &graph, Workspace &work, bool vertical) {
  work.vertical = vertical;
  work.outline = false;
  work.levelExtent.fill(0);

  for (std::size_t n = graph.nodeCount; n-- > 0;) {
    const auto index = work.order[n];
    auto &item = work.items[index];
    double childrenSpan{};
    std::size_t children{};

    for (std::size_t e = 0; e < graph.edgeCount; ++e) {
      if (graph.edges[e].from == index) {
        childrenSpan += work.items[graph.edges[e].to].crossSpan;
        ++children;
      }
    }

    if (children > 1) {
      childrenSpan += SIBLING_GAP * (children - 1);
    }

    const double ownSpan = vertical ? item.width : work.nodeHeight;
    item.crossSpan = std::max(ownSpan, childrenSpan);
    work.levelExtent[item.depth] = std::max(work.levelExtent[item.depth], vertical ? work.nodeHeight : item.width);
  }

  double primaryEnd = PAD;

  for (std::size_t level = 0; level < work.levels; ++level) {
    work.levelStart[level] = primaryEnd;
    primaryEnd += work.levelExtent[level] + GAP;
  }

  const double primarySize = primaryEnd - GAP + PAD;
  const double crossSize = work.items[graph.root].crossSpan + PAD * 2;
  work.width = vertical ? crossSize : primarySize;
  work.height = vertical ? primarySize : crossSize;
  work.items[graph.root].crossStart = PAD;

  for (std::size_t n = 0; n < graph.nodeCount; ++n) {
    const auto index = work.order[n];
    auto &item = work.items[index];
    const double ownSpan = vertical ? item.width : work.nodeHeight;
    const double crossPosition = std::floor(item.crossStart + (item.crossSpan - ownSpan) / 2);
    item.x = vertical ? crossPosition : work.levelStart[item.depth];
    item.y = vertical ? work.levelStart[item.depth] : crossPosition;
    double childrenSpan{};
    std::size_t children{};

    for (std::size_t e = 0; e < graph.edgeCount; ++e) {
      if (graph.edges[e].from == index) {
        childrenSpan += work.items[graph.edges[e].to].crossSpan;
        ++children;
      }
    }

    if (children > 1) {
      childrenSpan += SIBLING_GAP * (children - 1);
    }

    double childStart = item.crossStart + (item.crossSpan - childrenSpan) / 2;

    for (std::size_t e = 0; e < graph.edgeCount; ++e) {
      if (graph.edges[e].from == index) {
        auto &child = work.items[graph.edges[e].to];
        child.crossStart = childStart;
        childStart += child.crossSpan + SIBLING_GAP;
      }
    }
  }
}

void compact(const Graph &graph, Workspace &work) {
  work.vertical = true;
  work.outline = true;
  work.width = 0;
  work.height = PAD * 2 + graph.nodeCount * work.nodeHeight + (graph.nodeCount - 1) * GAP;

  // Preorder keeps descendants between their parent and the next sibling. The
  // parent's connector rail therefore stays outside every intervening node.
  std::array<std::size_t, MAX_NODES> stack{};
  std::size_t pending = 1;
  std::size_t row{};
  stack[0] = graph.root;

  while (pending != 0) {
    const auto index = stack[--pending];
    auto &item = work.items[index];
    item.x = PAD + item.depth * OUTLINE_INDENT;
    item.y = PAD + row++ * (work.nodeHeight + GAP);
    work.width = std::max(work.width, item.x + item.width + PAD);

    for (std::size_t e = graph.edgeCount; e-- > 0;) {
      if (graph.edges[e].from == index) {
        stack[pending++] = graph.edges[e].to;
      }
    }
  }
}

bool fits(const Workspace &work, const Options &options) {
  return work.width <= options.maxWidth && work.height <= options.maxHeight;
}

std::expected<void, Error> line(portals::drawing::Builder &builder, portals::drawing::Point from,
                                portals::drawing::Point to, const Options &options) {
  if (from.x == to.x && from.y == to.y) {
    return {};
  }

  auto result = builder.line(from, to, BORDER, options.foreground);

  if (!result) {
    return std::unexpected(drawingError(result.error()));
  }

  return {};
}

std::expected<void, Error> connector(portals::drawing::Builder &builder, const Item &parent, const Item &child,
                                     const Workspace &work, const Options &options) {
  using Point = portals::drawing::Point;
  Point start;
  Point end;
  Point bend1;
  Point bend2;
  const bool arrowDown = work.vertical && !work.outline;

  if (work.outline) {
    start = {parent.x + PAD, parent.y + work.nodeHeight};
    end = {child.x, child.y + work.nodeHeight / 2};
    bend1 = {start.x, end.y};
    bend2 = bend1;
  } else if (work.vertical) {
    start = {parent.x + parent.width / 2, parent.y + work.nodeHeight};
    end = {child.x + child.width / 2, child.y};
    bend1 = {start.x, (start.y + end.y) / 2};
    bend2 = {end.x, bend1.y};
  } else {
    start = {parent.x + parent.width, parent.y + work.nodeHeight / 2};
    end = {child.x, child.y + work.nodeHeight / 2};
    // Use the level boundary, not the individual node's right edge. Siblings
    // of unequal widths then share a rail outside every rectangle.
    const double rail = work.levelStart[parent.depth] + work.levelExtent[parent.depth] + GAP / 2;
    bend1 = {rail, start.y};
    bend2 = {rail, end.y};
  }

  const Point head1{end.x - ARROW, end.y - ARROW};
  const Point head2 = arrowDown ? Point{end.x + ARROW, end.y - ARROW} : Point{end.x - ARROW, end.y + ARROW};
  const std::array segments{std::pair{start, bend1}, std::pair{bend1, bend2}, std::pair{bend2, end},
                            std::pair{head1, end}, std::pair{head2, end}};

  for (const auto &[from, to] : segments) {
    auto result = line(builder, from, to, options);

    if (!result) {
      return result;
    }
  }

  return {};
}

std::expected<void, Error> node(portals::drawing::Builder &builder, const Item &item, std::string_view label,
                                const portals::drawing::Font &font, const Workspace &work, const Options &options) {
  auto outer = builder.rectangle({item.x, item.y}, item.width, work.nodeHeight, options.foreground);

  if (!outer) {
    return std::unexpected(drawingError(outer.error()));
  }

  auto fill = builder.rectangle({item.x + BORDER, item.y + BORDER}, item.width - BORDER * 2,
                                work.nodeHeight - BORDER * 2, options.fill);

  if (!fill) {
    return std::unexpected(drawingError(fill.error()));
  }

  const auto &metrics = item.metrics;
  const double inkWidth = metrics.inkRight - metrics.inkLeft;
  const double inkHeight = metrics.inkBottom - metrics.inkTop;
  const portals::drawing::Point origin{item.x + (item.width - inkWidth) / 2 - metrics.inkLeft,
                                       item.y + (work.nodeHeight - inkHeight) / 2 - metrics.inkTop};
  auto text = builder.text(font, label, origin, options.fontHeight, options.foreground);

  if (!text) {
    return std::unexpected(drawingError(text.error()));
  }

  return {};
}
} // namespace

std::expected<Prepared, Error> prepareTree(const Graph &graph, const portals::drawing::Font &font,
                                           const std::shared_ptr<portals::SourceBudget> &budget, const Options &options,
                                           std::stop_token stop) {
  auto credit = budget->reserve({.bytes = sizeof(Workspace)});

  if (!credit) {
    if (credit.error() == portals::SourceError::WOULD_BLOCK) {
      return std::unexpected(Error::WOULD_BLOCK);
    }

    return std::unexpected(credit.error() == portals::SourceError::NO_MEMORY ? Error::NO_MEMORY : Error::LIMIT);
  }

  try {
    Workspace work;
    auto measured = measure(graph, font, options, work, stop);

    if (!measured) {
      return std::unexpected(measured.error());
    }

    layered(graph, work, graph.vertical);

    if (!fits(work, options) && !graph.vertical) {
      layered(graph, work, true);
    }

    if (!fits(work, options)) {
      compact(graph, work);
    }

    if (!fits(work, options)) {
      return std::unexpected(Error::LIMIT);
    }

    portals::drawing::Limits limits;
    limits.maxCommands = options.maxItems * COMMANDS_PER_NODE;
    auto builder = portals::drawing::Builder::create(budget, limits);

    if (!builder) {
      return std::unexpected(drawingError(builder.error()));
    }

    for (std::size_t e = 0; e < graph.edgeCount; ++e) {
      if (stop.stop_requested()) {
        return std::unexpected(Error::CANCELLED);
      }

      const auto &edge = graph.edges[e];
      auto drawn = connector(*builder, work.items[edge.from], work.items[edge.to], work, options);

      if (!drawn) {
        return std::unexpected(drawn.error());
      }
    }

    for (std::size_t i = 0; i < graph.nodeCount; ++i) {
      if (stop.stop_requested()) {
        return std::unexpected(Error::CANCELLED);
      }

      auto drawn = node(*builder, work.items[i], graph.nodes[i].label, font, work, options);

      if (!drawn) {
        return std::unexpected(drawn.error());
      }
    }

    auto scene = std::move(*builder).finish();

    if (!scene) {
      return std::unexpected(drawingError(scene.error()));
    }

    return Prepared{
      std::move(*scene), {static_cast<int>(std::ceil(work.width)), static_cast<int>(std::ceil(work.height))}, 0};
  } catch (const std::bad_alloc &) {
    return std::unexpected(Error::NO_MEMORY);
  }
}
} // namespace reader_diagrams::detail
