// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <array>
#include <reader_diagrams/reader_diagrams.hpp>

namespace reader_diagrams::detail {
inline constexpr std::size_t MAX_NODES = 128;
inline constexpr std::size_t NO_NODE = MAX_NODES;

// Views borrow the source only while parsing and preparing. Builder::text copies
// every label before a prepared scene can escape its caller.
struct Node {
  std::string_view id;
  std::string_view label;
  std::size_t parent{NO_NODE};
  bool explicitLabel{};
};

struct Edge {
  std::size_t from{};
  std::size_t to{};
};

struct Graph {
  std::array<Node, MAX_NODES> nodes{};
  std::array<Edge, MAX_NODES - 1> edges{};
  std::size_t nodeCount{};
  std::size_t edgeCount{};
  std::size_t root{NO_NODE};
  bool vertical{};
  bool branching{};
};

std::expected<Graph, Error> parseMermaid(std::string_view input, std::size_t maxItems);
std::expected<Prepared, Error> prepareTree(const Graph &graph, const portals::drawing::Font &font,
                                           const std::shared_ptr<portals::SourceBudget> &budget, const Options &options,
                                           std::stop_token stop);
} // namespace reader_diagrams::detail
