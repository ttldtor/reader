// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "mermaid.hpp"
#include <algorithm>
#include <cstdint>

namespace reader_diagrams::detail {
namespace {
bool isIdStart(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool isIdChar(char c) {
  return isIdStart(c) || (c >= '0' && c <= '9');
}

bool validUtf8(std::string_view text) {
  for (std::size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i++]);

    if (c < 0x80) {
      if (c < 0x20 || c == 0x7f) {
        return false;
      }

      continue;
    }

    unsigned length{};
    std::uint32_t scalar{};

    if (c >= 0xc2 && c <= 0xdf) {
      length = 1;
      scalar = c & 0x1f;
    } else if (c >= 0xe0 && c <= 0xef) {
      length = 2;
      scalar = c & 0x0f;
    } else if (c >= 0xf0 && c <= 0xf4) {
      length = 3;
      scalar = c & 0x07;
    } else {
      return false;
    }

    if (length > text.size() - i) {
      return false;
    }

    for (unsigned j = 0; j < length; ++j) {
      const auto continuation = static_cast<unsigned char>(text[i++]);

      if ((continuation & 0xc0) != 0x80) {
        return false;
      }

      scalar = (scalar << 6) | (continuation & 0x3f);
    }

    if ((length == 2 && scalar < 0x800) || (length == 3 && scalar < 0x10000) ||
        (scalar >= 0xd800 && scalar <= 0xdfff) || scalar > 0x10ffff || (scalar >= 0x80 && scalar <= 0x9f)) {
      return false;
    }
  }

  return true;
}

class Parser {
public:
  Parser(std::string_view input, std::size_t maxItems) : input_(input), maxItems_(maxItems) {
  }

  std::expected<Graph, Error> parse() {
    skipSpace();

    const auto header = identifier();

    if (header != "flowchart" && header != "graph") {
      return std::unexpected(Error::UNSUPPORTED);
    }

    if (pos_ == input_.size() || (input_[pos_] != ' ' && input_[pos_] != '\t')) {
      return std::unexpected(Error::INVALID_INPUT);
    }

    skipHorizontal();

    const auto direction = identifier();

    if (direction != "LR" && direction != "TB" && direction != "TD") {
      return std::unexpected(Error::UNSUPPORTED);
    }

    graph_.vertical = direction != "LR";
    skipHorizontal();

    if (pos_ == input_.size() || (input_[pos_] != '\n' && input_[pos_] != '\r')) {
      return std::unexpected(Error::INVALID_INPUT);
    }

    skipSpace();

    while (pos_ < input_.size()) {
      auto from = node();

      if (!from) {
        return std::unexpected(from.error());
      }

      while (true) {
        const bool lineBreak = skipSpace();

        if (input_.substr(pos_, 3) != "-->") {
          if (pos_ != input_.size() && !lineBreak) {
            return std::unexpected(Error::UNSUPPORTED);
          }

          break;
        }

        pos_ += 3;
        skipSpace();

        auto to = node();

        if (!to) {
          return std::unexpected(to.error());
        }

        auto linked = edge(*from, *to);

        if (!linked) {
          return std::unexpected(linked.error());
        }

        from = to;
      }
    }

    auto checked = validateTree();

    if (!checked) {
      return std::unexpected(checked.error());
    }

    return graph_;
  }

private:
  void skipHorizontal() {
    while (pos_ < input_.size() && (input_[pos_] == ' ' || input_[pos_] == '\t')) {
      ++pos_;
    }
  }

  bool skipSpace() {
    bool lineBreak{};

    while (pos_ < input_.size()) {
      const char c = input_[pos_];

      if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
        break;
      }

      lineBreak = lineBreak || c == '\r' || c == '\n';
      ++pos_;
    }

    return lineBreak;
  }

  std::string_view identifier() {
    const auto start = pos_;

    while (pos_ < input_.size() && isIdChar(input_[pos_])) {
      ++pos_;
    }

    return input_.substr(start, pos_ - start);
  }

  std::expected<std::string_view, Error> label() {
    ++pos_;

    const bool quoted = pos_ < input_.size() && input_[pos_] == '"';

    if (quoted) {
      ++pos_;
    }

    const auto begin = pos_;

    while (pos_ < input_.size() && input_[pos_] != '\r' && input_[pos_] != '\n' &&
           (quoted ? input_[pos_] != '"' : input_[pos_] != ']')) {
      const char ch = input_[pos_];
      const auto byte = static_cast<unsigned char>(ch);

      if (ch == '\\' || ch == '&' || ch == '<' || ch == '`' || (quoted && (ch == '*' || ch == '~' || ch == '_')) ||
          (!quoted && (byte >= 128 || !(isIdChar(ch) || ch == ' ' || ch == '-' || ch == '.')))) {
        return std::unexpected(Error::UNSUPPORTED);
      }

      ++pos_;
    }

    if (pos_ == begin || pos_ == input_.size() || input_[pos_] == '\r' || input_[pos_] == '\n') {
      return std::unexpected(Error::INVALID_INPUT);
    }

    const auto text = input_.substr(begin, pos_ - begin);

    if (!validUtf8(text)) {
      return std::unexpected(Error::INVALID_INPUT);
    }

    if (quoted) {
      ++pos_;

      if (pos_ == input_.size() || input_[pos_] != ']') {
        return std::unexpected(Error::INVALID_INPUT);
      }
    }

    ++pos_;

    return text;
  }

  std::expected<std::size_t, Error> node() {
    if (pos_ == input_.size()) {
      return std::unexpected(Error::INVALID_INPUT);
    }

    if (!isIdStart(input_[pos_])) {
      return std::unexpected(Error::UNSUPPORTED);
    }

    const auto id = identifier();

    if (id == "end") {
      return std::unexpected(Error::UNSUPPORTED);
    }

    std::size_t index{};

    while (index < graph_.nodeCount && graph_.nodes[index].id != id) {
      ++index;
    }

    if (index == graph_.nodeCount) {
      if (graph_.nodeCount == maxItems_) {
        return std::unexpected(Error::LIMIT);
      }

      graph_.nodes[index].id = id;
      graph_.nodes[index].label = id;
      ++graph_.nodeCount;
    }

    if (pos_ < input_.size() && input_[pos_] == '[') {
      auto text = label();

      if (!text) {
        return std::unexpected(text.error());
      }

      auto &target = graph_.nodes[index];

      if (target.explicitLabel && target.label != *text) {
        return std::unexpected(Error::INVALID_INPUT);
      }

      target.label = *text;
      target.explicitLabel = true;
    }

    return index;
  }

  std::expected<void, Error> edge(std::size_t from, std::size_t to) {
    if (from == to || graph_.nodes[to].parent != NO_NODE) {
      return std::unexpected(Error::UNSUPPORTED);
    }

    if (graph_.edgeCount == graph_.edges.size()) {
      return std::unexpected(Error::LIMIT);
    }

    graph_.nodes[to].parent = from;
    graph_.edges[graph_.edgeCount++] = {from, to};

    return {};
  }

  std::expected<void, Error> validateTree() {
    if (graph_.nodeCount < 2) {
      return std::unexpected(Error::INVALID_INPUT);
    }

    for (std::size_t i = 0; i < graph_.nodeCount; ++i) {
      if (graph_.nodes[i].parent == NO_NODE) {
        if (graph_.root != NO_NODE) {
          return std::unexpected(Error::UNSUPPORTED);
        }

        graph_.root = i;
      }
    }

    if (graph_.root == NO_NODE || graph_.edgeCount + 1 != graph_.nodeCount) {
      return std::unexpected(Error::UNSUPPORTED);
    }

    // Every non-root node has one parent. Reachability still needs checking:
    // a disconnected cycle can otherwise coexist with a rooted component.
    std::array<std::size_t, MAX_NODES> queue{};
    std::size_t visited = 1;
    queue[0] = graph_.root;

    for (std::size_t next = 0; next < visited; ++next) {
      std::size_t children{};

      for (std::size_t i = 0; i < graph_.edgeCount; ++i) {
        if (graph_.edges[i].from == queue[next]) {
          queue[visited++] = graph_.edges[i].to;
          ++children;
        }
      }

      graph_.branching = graph_.branching || children > 1;
    }

    if (visited != graph_.nodeCount) {
      return std::unexpected(Error::UNSUPPORTED);
    }

    return {};
  }

  std::string_view input_;
  std::size_t maxItems_;
  std::size_t pos_{};
  Graph graph_;
};
} // namespace

std::expected<Graph, Error> parseMermaid(std::string_view input, std::size_t maxItems) {
  return Parser(input, maxItems).parse();
}
} // namespace reader_diagrams::detail
