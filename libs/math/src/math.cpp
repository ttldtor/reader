// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <reader_math/reader_math.hpp>
#include <vector>

namespace reader_math {
namespace {
constexpr std::size_t MAX_ITEMS = 4096;
constexpr std::size_t MAX_DEPTH = 32;
constexpr std::size_t NONE = std::numeric_limits<std::size_t>::max();
constexpr double PADDING = 4;
constexpr double MIN_FONT_HEIGHT = 4;
constexpr double SCRIPT_SCALE = 0.65;
constexpr double FRACTION_SCALE = 0.85;
constexpr double INTEGRAL_WIDTH = 0.55, INTEGRAL_HEIGHT = 1.8;
constexpr double INTEGRAL_UPPER_END_X = 0.90, INTEGRAL_LOWER_END_X = 0.10;
constexpr double INFINITY_WIDTH = 0.8, INFINITY_HEIGHT = 0.35;
constexpr double THIN_SPACE = 1.0 / 6.0;
constexpr std::size_t CURVE_STEPS = 16, INFINITY_STEPS = 32;

Error mapSource(portals::SourceError error) {
  if (error == portals::SourceError::WOULD_BLOCK)
    return Error::WOULD_BLOCK;

  if (error == portals::SourceError::NO_MEMORY)
    return Error::NO_MEMORY;

  return Error::LIMIT;
}

Error mapDrawing(portals::drawing::Error error) {
  using E = portals::drawing::Error;

  if (error == E::WOULD_BLOCK)
    return Error::WOULD_BLOCK;

  if (error == E::ALLOCATION_FAILURE)
    return Error::NO_MEMORY;

  if (error == E::CANCELLED)
    return Error::CANCELLED;

  if (error == E::RESOURCE_LIMIT)
    return Error::LIMIT;

  if (error == E::UNSUPPORTED_GLYPH)
    return Error::UNSUPPORTED;

  return Error::DRAWING_FAILURE;
}

enum class Kind {
  ROW,
  TEXT,
  SPACE,
  INTEGRAL,
  INFINITY_SIGN,
  FRACTION,
  ROOT,
  MATRIX,
  MATRIX_ROW,
  SCRIPTS,
  PRESCRIPTS
};

// Every node has exactly one parent. Child offsets and ink bounds are relative
// to that parent's baseline; only the finished drawing scene escapes preparation.
struct Box {
  double advance{}, left{}, top{}, right{}, bottom{};
};

struct Node {
  Kind kind{};
  std::string_view text;
  std::size_t first{NONE}, next{NONE}, upper{NONE}, lower{NONE};
  std::size_t columns{};
  Box box;
  double x{}, y{}, fontHeight{}, axis{}, stroke{};
  double decorationTop{}, decorationBottom{}, decorationWidth{};
};

class Parser {
public:
  Parser(std::string_view input, std::size_t maxItems, std::vector<Node> *nodes = nullptr, std::stop_token stop = {})
      : input_(input), maxItems_(maxItems), nodes_(nodes), stop_(stop) {
  }

  std::expected<std::size_t, Error> parse() {
    auto row = sequence(0);

    if (!row)
      return row;

    if (position_ != input_.size())
      return std::unexpected(Error::INVALID_INPUT);

    return row;
  }

private:
  void whitespace() {
    while (position_ < input_.size() && (input_[position_] == ' ' || input_[position_] == '\t' ||
                                         input_[position_] == '\n' || input_[position_] == '\r'))
      ++position_;
  }

  std::expected<std::size_t, Error> add(Kind kind, std::string_view text = {}) {
    if (stop_.stop_requested())
      return std::unexpected(Error::CANCELLED);

    if (count_ == maxItems_)
      return std::unexpected(Error::LIMIT);

    if (nodes_)
      nodes_->push_back(Node{.kind = kind, .text = text});

    return count_++;
  }

  std::expected<std::size_t, Error> group(std::size_t depth, bool allowEmpty = false) {
    whitespace();

    if (position_ == input_.size() || input_[position_] != '{')
      return std::unexpected(Error::INVALID_INPUT);

    ++position_;
    whitespace();

    if (allowEmpty && position_ < input_.size() && input_[position_] == '}') {
      ++position_;

      return NONE;
    }

    auto row = sequence(depth + 1);

    if (!row)
      return row;

    if (position_ == input_.size() || input_[position_] != '}')
      return std::unexpected(Error::INVALID_INPUT);

    ++position_;

    return row;
  }

  std::expected<std::size_t, Error> prescript(std::size_t depth) {
    auto node = add(Kind::PRESCRIPTS);

    if (!node)
      return node;

    auto upper = group(depth, true);

    if (!upper)
      return upper;

    auto lower = group(depth, true);

    if (!lower)
      return lower;

    auto base = group(depth);

    if (!base)
      return base;

    if (nodes_) {
      auto &value = (*nodes_)[*node];
      value.first = *base;
      value.upper = *upper;
      value.lower = *lower;
    }

    return node;
  }

  std::expected<std::string_view, Error> environment() {
    whitespace();

    if (position_ == input_.size() || input_[position_] != '{')
      return std::unexpected(Error::INVALID_INPUT);

    const auto start = ++position_;

    while (position_ < input_.size() && input_[position_] >= 'a' && input_[position_] <= 'z')
      ++position_;

    if (position_ == input_.size() || input_[position_] != '}')
      return std::unexpected(Error::INVALID_INPUT);

    const auto name = input_.substr(start, position_ - start);
    ++position_;

    return name;
  }

  void append(std::size_t parent, std::size_t previous, std::size_t child) {
    if (!nodes_)
      return;

    if (previous == NONE)
      (*nodes_)[parent].first = child;
    else
      (*nodes_)[previous].next = child;
  }

  std::expected<std::size_t, Error> matrix(std::size_t depth) {
    auto name = environment();

    if (!name)
      return std::unexpected(name.error());

    if (*name != "matrix" && *name != "pmatrix" && *name != "bmatrix")
      return std::unexpected(Error::UNSUPPORTED);

    auto matrix = add(Kind::MATRIX, *name);

    if (!matrix)
      return matrix;

    std::size_t columns = 0, previousRow = NONE;

    while (true) {
      auto row = add(Kind::MATRIX_ROW);

      if (!row)
        return row;

      append(*matrix, previousRow, *row);
      previousRow = *row;
      std::size_t count = 0, previousCell = NONE;

      while (true) {
        auto cell = sequence(depth + 1, true);

        if (!cell)
          return cell;

        append(*row, previousCell, *cell);
        previousCell = *cell;
        ++count;

        if (position_ == input_.size() || input_[position_] != '&')
          break;

        ++position_;
      }

      if (columns != 0 && columns != count)
        return std::unexpected(Error::INVALID_INPUT);

      columns = count;

      if (input_.substr(position_, 2) == R"(\\)") {
        position_ += 2;

        continue;
      }

      if (input_.substr(position_, 4) != R"(\end)")
        return std::unexpected(Error::INVALID_INPUT);

      position_ += 4;
      auto end = environment();

      if (!end || *end != *name)
        return std::unexpected(Error::INVALID_INPUT);

      if (nodes_)
        (*nodes_)[*matrix].columns = columns;

      return matrix;
    }
  }

  std::expected<std::size_t, Error> primary(std::size_t depth) {
    whitespace();

    if (depth > MAX_DEPTH)
      return std::unexpected(Error::LIMIT);

    if (position_ == input_.size())
      return std::unexpected(Error::INVALID_INPUT);

    const auto start = position_;
    const auto character = static_cast<unsigned char>(input_[position_]);

    if (character == '{')
      return group(depth);

    if (character == '\\') {
      ++position_;

      if (position_ < input_.size() && input_[position_] == ',') {
        ++position_;

        return add(Kind::SPACE);
      }

      while (position_ < input_.size() && ((input_[position_] >= 'a' && input_[position_] <= 'z') ||
                                           (input_[position_] >= 'A' && input_[position_] <= 'Z')))
        ++position_;

      const auto command = input_.substr(start + 1, position_ - start - 1);

      if (command == "pi")
        return add(Kind::TEXT, "\xCF\x80");

      if (command == "sin" || command == "cos" || command == "tan" || command == "exp" || command == "log")
        return add(Kind::TEXT, command);

      if (command == "infty")
        return add(Kind::INFINITY_SIGN);

      if (command == "int")
        return add(Kind::INTEGRAL);

      if (command == "prescript")
        return prescript(depth);

      if (command == "begin")
        return matrix(depth);

      if (command == "sqrt") {
        auto root = add(Kind::ROOT);

        if (!root)
          return root;

        auto radicand = group(depth);

        if (!radicand)
          return radicand;

        if (nodes_)
          (*nodes_)[*root].first = *radicand;

        return root;
      }

      if (command != "frac")
        return std::unexpected(Error::UNSUPPORTED);

      auto fraction = add(Kind::FRACTION);

      if (!fraction)
        return fraction;

      auto numerator = group(depth);

      if (!numerator)
        return numerator;

      auto denominator = group(depth);

      if (!denominator)
        return denominator;

      if (nodes_) {
        (*nodes_)[*fraction].upper = *numerator;
        (*nodes_)[*fraction].lower = *denominator;
      }

      return fraction;
    }

    if (character < 33 || character > 126 || character == '}' || character == '^' || character == '_')
      return std::unexpected(Error::INVALID_INPUT);

    ++position_;

    return add(Kind::TEXT, input_.substr(start, 1));
  }

  std::expected<std::size_t, Error> atom(std::size_t depth) {
    auto base = primary(depth);

    if (!base)
      return base;

    std::size_t scripts = NONE;
    bool hasUpper = false, hasLower = false;

    while (true) {
      whitespace();

      if (position_ == input_.size() || (input_[position_] != '^' && input_[position_] != '_'))
        return scripts == NONE ? base : std::expected<std::size_t, Error>{scripts};

      const bool upper = input_[position_++] == '^';

      if (upper ? hasUpper : hasLower)
        return std::unexpected(Error::INVALID_INPUT);

      if (scripts == NONE) {
        auto node = add(Kind::SCRIPTS);

        if (!node)
          return node;

        scripts = *node;

        if (nodes_)
          (*nodes_)[scripts].first = *base;
      }

      auto script = primary(depth + 1);

      if (!script)
        return script;

      if (upper)
        hasUpper = true;
      else
        hasLower = true;

      if (nodes_) {
        auto &node = (*nodes_)[scripts];
        (upper ? node.upper : node.lower) = *script;
      }
    }
  }

  std::expected<std::size_t, Error> sequence(std::size_t depth, bool matrixCell = false) {
    if (depth > MAX_DEPTH)
      return std::unexpected(Error::LIMIT);

    auto row = add(Kind::ROW);

    if (!row)
      return row;

    std::size_t previous = NONE;
    whitespace();

    while (position_ < input_.size() && input_[position_] != '}') {
      if (matrixCell && (input_[position_] == '&' || input_.substr(position_, 2) == R"(\\)" ||
                         input_.substr(position_, 4) == R"(\end)"))
        break;

      auto child = atom(depth);

      if (!child)
        return child;

      if (nodes_) {
        if (previous == NONE)
          (*nodes_)[*row].first = *child;
        else
          (*nodes_)[previous].next = *child;
      }

      previous = *child;
    }

    if (previous == NONE)
      return std::unexpected(Error::INVALID_INPUT);

    return row;
  }

  std::string_view input_;
  std::size_t maxItems_, position_{}, count_{};
  std::vector<Node> *nodes_;
  std::stop_token stop_;
};

void include(Box &parent, const Node &child) {
  parent.left = std::min(parent.left, child.x + child.box.left);
  parent.right = std::max(parent.right, child.x + child.box.right);
  parent.top = std::min(parent.top, child.y + child.box.top);
  parent.bottom = std::max(parent.bottom, child.y + child.box.bottom);
}

class Layout {
public:
  Layout(std::vector<Node> &nodes, const portals::drawing::Font &font, std::stop_token stop)
      : nodes_(nodes), font_(font), stop_(stop) {
  }

  std::expected<void, Error> measure(std::size_t index, double size) {
    if (stop_.stop_requested())
      return std::unexpected(Error::CANCELLED);

    auto &node = nodes_[index];
    node.fontHeight = size;

    switch (node.kind) {
    case Kind::TEXT: {
      auto metrics = font_.measure(node.text, size);

      if (!metrics)
        return std::unexpected(mapDrawing(metrics.error()));

      node.box = {metrics->advance, metrics->inkLeft, metrics->inkTop, metrics->inkRight, metrics->inkBottom};

      return {};
    }
    case Kind::SPACE:
      node.box.advance = size * THIN_SPACE;
      node.box.right = node.box.advance;

      return {};
    case Kind::INTEGRAL:
    case Kind::INFINITY_SIGN:
      return symbol(node, size);
    case Kind::ROW:
      return row(node, size);
    case Kind::FRACTION:
      return fraction(node, size);
    case Kind::ROOT:
      return root(node, size);
    case Kind::MATRIX:
      return matrix(node, size);
    case Kind::MATRIX_ROW:
      return std::unexpected(Error::INVALID_INPUT);
    case Kind::SCRIPTS:
      return scripts(node, size);
    case Kind::PRESCRIPTS:
      return scripts(node, size, true);
    }

    return std::unexpected(Error::INVALID_INPUT);
  }

  std::expected<void, Error> draw(std::size_t index, portals::drawing::Builder &builder, portals::drawing::Point origin,
                                  portals::drawing::Color foreground) const {
    if (stop_.stop_requested())
      return std::unexpected(Error::CANCELLED);

    const auto &node = nodes_[index];
    origin.x += node.x;
    origin.y += node.y;

    if (node.kind == Kind::SPACE)
      return {};

    if (node.kind == Kind::INTEGRAL || node.kind == Kind::INFINITY_SIGN)
      return drawSymbol(node, builder, origin, foreground);

    if (node.kind == Kind::TEXT) {
      auto text = builder.text(font_, node.text, origin, node.fontHeight, foreground);

      if (!text)
        return std::unexpected(mapDrawing(text.error()));

      return {};
    }

    if (node.kind == Kind::ROOT || node.kind == Kind::MATRIX) {
      auto ornament = drawOrnament(node, builder, origin, foreground);

      if (!ornament)
        return ornament;
    }

    if (node.kind == Kind::FRACTION) {
      auto line = builder.line({origin.x, origin.y + node.axis}, {origin.x + node.box.advance, origin.y + node.axis},
                               node.stroke, foreground);

      if (!line)
        return std::unexpected(mapDrawing(line.error()));
    }

    for (auto child = node.first; child != NONE; child = nodes_[child].next) {
      auto result = draw(child, builder, origin, foreground);

      if (!result)
        return result;
    }

    for (auto child : {node.upper, node.lower}) {
      if (child == NONE)
        continue;

      auto result = draw(child, builder, origin, foreground);

      if (!result)
        return result;
    }

    return {};
  }

private:
  std::expected<void, Error> symbol(Node &node, double size) {
    auto reference = font_.measure("=", size);

    if (!reference)
      return std::unexpected(mapDrawing(reference.error()));

    const bool integral = node.kind == Kind::INTEGRAL;
    const double width = size * (integral ? INTEGRAL_WIDTH : INFINITY_WIDTH);
    const double height = size * (integral ? INTEGRAL_HEIGHT : INFINITY_HEIGHT);
    node.axis = (reference->inkTop + reference->inkBottom) / 2;
    node.stroke = std::max(1.0, size * 0.06);
    const double allowance = node.stroke / 2 + 1;
    node.box = {width, -allowance, node.axis - height / 2 - allowance, width + allowance,
                node.axis + height / 2 + allowance};

    return {};
  }

  std::expected<void, Error> drawSymbol(const Node &node, portals::drawing::Builder &builder,
                                        portals::drawing::Point origin, portals::drawing::Color color) const {
    using Point = portals::drawing::Point;
    const bool integral = node.kind == Kind::INTEGRAL;
    const double width = node.fontHeight * (integral ? INTEGRAL_WIDTH : INFINITY_WIDTH);
    const double height = node.fontHeight * (integral ? INTEGRAL_HEIGHT : INFINITY_HEIGHT);
    auto point = [&](Point p) {
      return Point{origin.x + p.x * width, origin.y + node.axis + (p.y - 0.5) * height};
    };
    auto line = [&](Point from, Point to) -> std::expected<void, Error> {
      if (stop_.stop_requested())
        return std::unexpected(Error::CANCELLED);

      auto drawn = builder.line(point(from), point(to), node.stroke, color);

      if (!drawn)
        return std::unexpected(mapDrawing(drawn.error()));

      return {};
    };

    // Authored normalized contours keep these two missing serif glyphs inside
    // the native math component. Sampling and scene commands have fixed bounds;
    // control points stay in the unit square used by the conservative ink box.
    if (integral) {
      constexpr std::array<std::array<Point, 4>, 3> CURVES{
        {{{{INTEGRAL_UPPER_END_X, 0.08}, {0.76, 0.00}, {0.60, 0.00}, {0.56, 0.20}}},
         {{{0.56, 0.20}, {0.51, 0.40}, {0.49, 0.60}, {0.44, 0.80}}},
         {{{0.44, 0.80}, {0.40, 1.00}, {0.24, 1.00}, {INTEGRAL_LOWER_END_X, 0.92}}}}};

      for (const auto &curve : CURVES) {
        auto previous = curve[0];

        for (std::size_t step = 1; step <= CURVE_STEPS; ++step) {
          const double t = static_cast<double>(step) / CURVE_STEPS;
          const double u = 1 - t;
          const Point next{
            u * u * u * curve[0].x + 3 * u * u * t * curve[1].x + 3 * u * t * t * curve[2].x + t * t * t * curve[3].x,
            u * u * u * curve[0].y + 3 * u * u * t * curve[1].y + 3 * u * t * t * curve[2].y + t * t * t * curve[3].y};
          auto drawn = line(previous, next);

          if (!drawn)
            return drawn;

          previous = next;
        }
      }
    } else {
      Point previous{0.5, 0.5};

      for (std::size_t step = 1; step <= INFINITY_STEPS; ++step) {
        const double angle = 2 * std::numbers::pi * static_cast<double>(step) / INFINITY_STEPS;
        const Point next{0.5 + 0.5 * std::sin(angle), 0.5 + 0.5 * std::sin(2 * angle)};
        auto drawn = line(previous, next);

        if (!drawn)
          return drawn;

        previous = next;
      }
    }

    return {};
  }

  bool isIntegral(const Node &node) const {
    if (node.kind == Kind::INTEGRAL)
      return true;

    if (node.kind == Kind::SCRIPTS || (node.kind == Kind::ROW && node.first != NONE && nodes_[node.first].next == NONE))
      return isIntegral(nodes_[node.first]);

    return false;
  }

  enum class Spacing {
    ORDINARY,
    BINARY,
    RELATION,
    OPERATOR,
    OPEN,
    CLOSE
  };

  bool namedFunction(const Node &node) const {
    if (node.kind != Kind::TEXT)
      return false;
    return node.text == "sin" || node.text == "cos" || node.text == "tan" || node.text == "exp" || node.text == "log";
  }

  Spacing spacing(const Node &node) const {
    if (isIntegral(node) || namedFunction(node))
      return Spacing::OPERATOR;

    if (node.kind != Kind::TEXT)
      return Spacing::ORDINARY;

    if (node.text == "+" || node.text == "-" || node.text == "*")
      return Spacing::BINARY;

    if (node.text == "=" || node.text == "<" || node.text == ">")
      return Spacing::RELATION;

    if (node.text == "(" || node.text == "[")
      return Spacing::OPEN;

    if (node.text == ")" || node.text == "]")
      return Spacing::CLOSE;

    return Spacing::ORDINARY;
  }

  std::expected<void, Error> row(Node &node, double size) {
    std::size_t previous = NONE;
    Spacing previousClass = Spacing::OPEN;
    bool operandExpected = true;
    constexpr double BINARY_SPACE = 0.22, RELATION_SPACE = 0.28, OPERATOR_SPACE = THIN_SPACE;
    auto space = [](Spacing value) {
      return value == Spacing::RELATION   ? RELATION_SPACE
             : value == Spacing::BINARY   ? BINARY_SPACE
             : value == Spacing::OPERATOR ? OPERATOR_SPACE
                                          : 0.0;
    };

    for (auto child = node.first; child != NONE; child = nodes_[child].next) {
      auto result = measure(child, size);

      if (!result)
        return result;

      auto &item = nodes_[child];
      const auto rawClass = spacing(item);
      auto currentClass = rawClass;
      const bool unary = operandExpected;
      const bool trailing = item.next == NONE || spacing(nodes_[item.next]) == Spacing::CLOSE;

      if (currentClass == Spacing::BINARY && (unary || trailing))
        currentClass = Spacing::ORDINARY;

      const bool functionParenthesis =
        currentClass == Spacing::OPEN && previous != NONE && namedFunction(nodes_[previous]);
      const double gap = functionParenthesis ? 0 : size * std::max(space(previousClass), space(currentClass));
      item.x = node.box.advance;

      if (previous != NONE && gap > 0) {
        const auto &before = nodes_[previous];
        // Use ink bounds too: a fraction bar extends past its nominal advance.
        item.x = std::max(item.x, before.x + before.box.right) + gap - std::min(0.0, item.box.left);
      }

      include(node.box, item);
      node.box.advance = item.x + item.box.advance;
      previous = child;
      previousClass = currentClass;
      if (item.kind != Kind::SPACE)
        operandExpected = rawClass == Spacing::OPEN || rawClass == Spacing::BINARY || rawClass == Spacing::RELATION ||
                          rawClass == Spacing::OPERATOR;
    }

    node.box.right = std::max(node.box.right, node.box.advance);

    return {};
  }

  std::expected<void, Error> fraction(Node &node, double size) {
    const double childSize = std::max(MIN_FONT_HEIGHT, size * FRACTION_SCALE);

    for (auto child : {node.upper, node.lower}) {
      auto result = measure(child, childSize);

      if (!result)
        return result;
    }

    auto axis = font_.measure("=", size);

    if (!axis)
      return std::unexpected(mapDrawing(axis.error()));

    auto &numerator = nodes_[node.upper];
    auto &denominator = nodes_[node.lower];
    const double innerWidth =
      std::max(numerator.box.right - numerator.box.left, denominator.box.right - denominator.box.left);
    const double sidePadding = std::max(2.0, size * 0.12);
    const double gap = std::max(2.0, size * 0.10);
    node.axis = (axis->inkTop + axis->inkBottom) / 2;
    node.stroke = std::max(1.0, size * 0.045);
    node.box.advance = innerWidth + sidePadding * 2;
    numerator.x = sidePadding + (innerWidth - (numerator.box.right - numerator.box.left)) / 2 - numerator.box.left;
    denominator.x =
      sidePadding + (innerWidth - (denominator.box.right - denominator.box.left)) / 2 - denominator.box.left;
    numerator.y = node.axis - node.stroke / 2 - gap - numerator.box.bottom;
    denominator.y = node.axis + node.stroke / 2 + gap - denominator.box.top;

    // Include the stroke caps and a raster rounding allowance, not just glyphs.
    const double allowance = node.stroke / 2 + 1;
    node.box.left = -allowance;
    node.box.right = node.box.advance + allowance;
    node.box.top = node.axis - allowance;
    node.box.bottom = node.axis + allowance;
    include(node.box, numerator);
    include(node.box, denominator);

    return {};
  }

  std::expected<void, Error> root(Node &node, double size) {
    auto result = measure(node.first, size);

    if (!result)
      return result;

    auto reference = font_.measure("=", size);

    if (!reference)
      return std::unexpected(mapDrawing(reference.error()));

    auto &radicand = nodes_[node.first];
    const double gap = std::max(2.0, size * 0.12);
    node.stroke = std::max(1.0, size * 0.045);
    node.decorationWidth = size * 0.55;
    node.decorationTop = (reference->inkTop + reference->inkBottom) / 2;
    node.decorationBottom = radicand.box.bottom + gap;
    node.axis = radicand.box.top - gap;
    radicand.x = node.decorationWidth + gap - radicand.box.left;
    node.box.advance = radicand.x + radicand.box.right + gap;

    const double allowance = node.stroke / 2 + 1;
    node.box = {node.box.advance, -allowance, node.axis - allowance, node.box.advance + allowance,
                node.decorationBottom + allowance};
    include(node.box, radicand);

    return {};
  }

  std::expected<void, Error> matrix(Node &node, double size) {
    std::vector<double> columnWidths(node.columns);

    // First measure every cell at the same text size. Row baselines follow the
    // tallest ascent/descent in that row; columns use the widest visible ink.
    for (auto rowIndex = node.first; rowIndex != NONE; rowIndex = nodes_[rowIndex].next) {
      auto &matrixRow = nodes_[rowIndex];
      std::size_t column = 0;

      for (auto cell = matrixRow.first; cell != NONE; cell = nodes_[cell].next) {
        auto measured = measure(cell, size);

        if (!measured)
          return measured;

        const auto &item = nodes_[cell];
        columnWidths[column] = std::max(columnWidths[column], item.box.right - item.box.left);
        ++column;
        include(matrixRow.box, item);
      }
    }

    auto reference = font_.measure("=", size);

    if (!reference)
      return std::unexpected(mapDrawing(reference.error()));

    const double columnGap = size * 0.65;
    const double rowGap = std::max(3.0, size * 0.35);
    const double delimiterGap = size * 0.15;
    const bool delimited = node.text != "matrix";
    double totalHeight = -rowGap, innerWidth = -columnGap;

    for (auto rowIndex = node.first; rowIndex != NONE; rowIndex = nodes_[rowIndex].next)
      totalHeight += nodes_[rowIndex].box.bottom - nodes_[rowIndex].box.top + rowGap;

    for (double width : columnWidths)
      innerWidth += width + columnGap;

    node.axis = (reference->inkTop + reference->inkBottom) / 2;
    node.stroke = std::max(1.0, size * 0.045);
    node.decorationWidth = delimited ? size * 0.32 : 0;
    node.decorationTop = node.axis - totalHeight / 2 - (delimited ? delimiterGap : 0);
    node.decorationBottom = node.axis + totalHeight / 2 + (delimited ? delimiterGap : 0);
    const double inset = delimited ? node.decorationWidth + delimiterGap : 0;
    double rowTop = node.axis - totalHeight / 2;

    for (auto rowIndex = node.first; rowIndex != NONE; rowIndex = nodes_[rowIndex].next) {
      auto &matrixRow = nodes_[rowIndex];
      const double rowHeight = matrixRow.box.bottom - matrixRow.box.top;
      matrixRow.y = rowTop - matrixRow.box.top;
      matrixRow.box = {};
      double columnLeft = inset;
      std::size_t column = 0;

      for (auto cell = matrixRow.first; cell != NONE; cell = nodes_[cell].next) {
        auto &item = nodes_[cell];
        const double width = columnWidths[column++];
        item.x = columnLeft + (width - (item.box.right - item.box.left)) / 2 - item.box.left;
        include(matrixRow.box, item);
        columnLeft += width + columnGap;
      }

      rowTop += rowHeight + rowGap;
    }

    const double advance = innerWidth + inset * 2;
    const double allowance = delimited ? node.stroke / 2 + 1 : 0;
    node.box = {advance, -allowance, node.decorationTop - allowance, advance + allowance,
                node.decorationBottom + allowance};

    for (auto rowIndex = node.first; rowIndex != NONE; rowIndex = nodes_[rowIndex].next)
      include(node.box, nodes_[rowIndex]);

    return {};
  }

  std::expected<void, Error> drawOrnament(const Node &node, portals::drawing::Builder &builder,
                                          portals::drawing::Point origin, portals::drawing::Color color) const {
    using Point = portals::drawing::Point;
    auto line = [&](Point from, Point to) -> std::expected<void, Error> {
      if (stop_.stop_requested())
        return std::unexpected(Error::CANCELLED);

      auto drawn =
        builder.line({origin.x + from.x, origin.y + from.y}, {origin.x + to.x, origin.y + to.y}, node.stroke, color);

      if (!drawn)
        return std::unexpected(mapDrawing(drawn.error()));

      return {};
    };

    if (node.kind == Kind::ROOT) {
      const double width = node.decorationWidth;
      const std::array<Point, 5> points{{{0, node.decorationTop},
                                         {width * 0.22, node.decorationTop - node.fontHeight * 0.08},
                                         {width * 0.48, node.decorationBottom},
                                         {width, node.axis},
                                         {node.box.advance, node.axis}}};

      for (std::size_t index = 1; index < points.size(); ++index) {
        auto drawn = line(points[index - 1], points[index]);

        if (!drawn)
          return drawn;
      }

      return {};
    }

    if (node.text == "matrix")
      return {};

    const double top = node.decorationTop, bottom = node.decorationBottom;
    const double width = node.decorationWidth;

    for (const bool right : {false, true}) {
      auto point = [&](double x, double y) {
        return Point{right ? node.box.advance - x : x, y};
      };

      if (node.text == "bmatrix") {
        const std::array<Point, 4> points{{point(width, top), point(0, top), point(0, bottom), point(width, bottom)}};

        for (std::size_t index = 1; index < points.size(); ++index) {
          auto drawn = line(points[index - 1], points[index]);

          if (!drawn)
            return drawn;
        }
      } else {
        auto previous = point(width, top);

        for (std::size_t step = 1; step <= CURVE_STEPS; ++step) {
          const double t = static_cast<double>(step) / CURVE_STEPS;
          const auto next = point(width * (1 - std::sin(std::numbers::pi * t)), top + (bottom - top) * t);
          auto drawn = line(previous, next);

          if (!drawn)
            return drawn;

          previous = next;
        }
      }
    }

    return {};
  }

  void alignCorners(Node &right, Node &left) {
    // A single-atom group is transparent: braces around a prescript must not
    // restore independent corner baselines. Rebuild each row on the way out.
    if (left.kind == Kind::ROW && left.first != NONE && nodes_[left.first].next == NONE) {
      alignCorners(right, nodes_[left.first]);
      const double advance = left.box.advance;
      left.box = {.advance = advance};
      include(left.box, nodes_[left.first]);
      left.box.right = std::max(left.box.right, advance);
      right.box = left.box;

      return;
    }

    if (left.kind != Kind::PRESCRIPTS)
      return;

    double upperBaseline = 0, lowerBaseline = 0;

    for (auto index : {left.upper, right.upper}) {
      if (index != NONE)
        upperBaseline = std::min(upperBaseline, nodes_[index].y);
    }

    for (auto index : {left.lower, right.lower}) {
      if (index != NONE)
        lowerBaseline = std::max(lowerBaseline, nodes_[index].y);
    }

    for (auto index : {left.upper, right.upper}) {
      if (index != NONE)
        nodes_[index].y = upperBaseline;
    }

    for (auto index : {left.lower, right.lower}) {
      if (index != NONE)
        nodes_[index].y = lowerBaseline;
    }

    // Sharing the farther baseline only increases each pair's clearance.
    // Rebuild the already measured left wrapper bounds before publishing them
    // through the outer right-index wrapper; its horizontal layout is unchanged.
    const double advance = left.box.advance;
    left.box = {.advance = advance};
    include(left.box, nodes_[left.first]);

    for (auto index : {left.upper, left.lower}) {
      if (index != NONE)
        include(left.box, nodes_[index]);
    }

    left.box.right = std::max(left.box.right, advance);
    right.box = left.box;
  }

  std::expected<void, Error> scripts(Node &node, double size, bool prepend = false) {
    auto result = measure(node.first, size);

    if (!result)
      return result;

    auto &base = nodes_[node.first];
    node.box = base.box;
    const double scriptX = std::max(base.box.advance, base.box.right) + size * 0.04;
    const double scriptSize = std::max(MIN_FONT_HEIGHT, size * SCRIPT_SCALE);

    auto reference = font_.measure("x", size);

    if (!reference)
      return std::unexpected(mapDrawing(reference.error()));

    const double xHeight = std::max(1.0, -reference->inkTop);
    constexpr double UPPER_SHIFT = 0.65, LOWER_SHIFT = 0.14;
    constexpr double UPPER_BOTTOM = 0.25, LOWER_TOP = 0.55, PAIR_GAP = 0.08;

    // Small indices overlap the vertical body of the base. Only tall script
    // contents and an upper/lower collision require additional displacement.
    for (auto child : {node.upper, node.lower}) {
      if (child == NONE)
        continue;

      result = measure(child, scriptSize);

      if (!result)
        return result;

      auto &script = nodes_[child];
      script.x = scriptX;
      script.y = child == node.upper ? std::min(-xHeight * UPPER_SHIFT, -xHeight * UPPER_BOTTOM - script.box.bottom)
                                     : std::max(size * LOWER_SHIFT, -xHeight * LOWER_TOP - script.box.top);

      if (!prepend && isIntegral(base)) {
        constexpr double LIMIT_OVERLAP = 0.10;
        script.y = child == node.upper ? base.box.top + size * LIMIT_OVERLAP - script.box.bottom
                                       : base.box.bottom - size * LIMIT_OVERLAP - script.box.top;
      }
    }

    if (node.upper != NONE && node.lower != NONE) {
      auto &upper = nodes_[node.upper];
      auto &lower = nodes_[node.lower];
      const double separation = lower.y + lower.box.top - upper.y - upper.box.bottom;
      const double correction = std::max(0.0, std::max(1.0, size * PAIR_GAP) - separation) / 2;
      upper.y -= correction;
      lower.y += correction;
    }

    if (!prepend)
      alignCorners(node, base);

    double columnWidth = 0;

    if (prepend) {
      for (auto child : {node.upper, node.lower}) {
        if (child != NONE)
          columnWidth = std::max(columnWidth, nodes_[child].box.right - nodes_[child].box.left);
      }

      // Right-align the left column by visible ink. Empty prescripts introduce
      // no horizontal offset; a nonempty column leaves a gap before base ink.
      const bool hasIndices = node.upper != NONE || node.lower != NONE;
      base.x = hasIndices ? columnWidth + size * 0.04 - std::min(0.0, base.box.left) : 0;
      node.box = {};
      include(node.box, base);
      node.box.advance = base.x + base.box.advance;
    }

    for (auto child : {node.upper, node.lower}) {
      if (child == NONE)
        continue;

      auto &script = nodes_[child];
      script.x = prepend ? columnWidth - script.box.right : scriptX;

      if (!prepend && child == node.lower && isIntegral(base)) {
        // The lower hook is left of the upper hook. Follow the same contour
        // displacement instead of forcing both limits into a right-hand column.
        script.x -= (INTEGRAL_UPPER_END_X - INTEGRAL_LOWER_END_X) * size * INTEGRAL_WIDTH;
      }

      include(node.box, script);

      if (!prepend)
        node.box.advance = std::max(node.box.advance, script.x + script.box.advance);
    }

    return {};
  }

  std::vector<Node> &nodes_;
  const portals::drawing::Font &font_;
  std::stop_token stop_;
};
} // namespace

std::expected<void, Error> validateFormula(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems) {
  if (maxInputBytes == 0 || maxItems == 0 || maxItems > MAX_ITEMS || input.size() > maxInputBytes)
    return std::unexpected(Error::LIMIT);

  auto parsed = Parser(input, maxItems).parse();

  if (!parsed)
    return std::unexpected(parsed.error());

  return {};
}

std::expected<Prepared, Error> prepareFormula(std::string_view input, const portals::drawing::Font &font,
                                              std::shared_ptr<portals::SourceBudget> budget, Options o,
                                              std::stop_token stop) {
  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  if (!budget || !font.valid() || o.maxItems == 0 || o.maxItems > MAX_ITEMS || o.maxInputBytes == 0 ||
      input.size() > o.maxInputBytes || o.maxWidth <= 0 || o.maxHeight <= 0 || !std::isfinite(o.fontHeight) ||
      o.fontHeight < MIN_FONT_HEIGHT || o.fontHeight > 128)
    return std::unexpected(Error::LIMIT);

  // Matrix column widths are temporary doubles. Across nested matrices, the
  // total number of simultaneously retained columns cannot exceed node count.
  auto credit = budget->reserve({.bytes = o.maxItems * (sizeof(Node) + sizeof(double))});

  if (!credit)
    return std::unexpected(mapSource(credit.error()));

  try {
    std::vector<Node> nodes;
    nodes.reserve(o.maxItems);
    auto parsed = Parser(input, o.maxItems, &nodes, stop).parse();

    if (!parsed)
      return std::unexpected(parsed.error());

    Layout layout(nodes, font, stop);
    auto measured = layout.measure(*parsed, o.fontHeight);

    if (!measured)
      return std::unexpected(measured.error());

    const auto &box = nodes[*parsed].box;
    const double width = std::ceil(box.right - box.left + PADDING * 2);
    const double height = std::ceil(box.bottom - box.top + PADDING * 2);

    if (width > o.maxWidth || height > o.maxHeight)
      return std::unexpected(Error::LIMIT);

    auto builder = portals::drawing::Builder::create(budget);

    if (!builder)
      return std::unexpected(mapDrawing(builder.error()));

    const double baseline = PADDING - box.top;
    auto drawn = layout.draw(*parsed, *builder, {PADDING - box.left, baseline}, o.foreground);

    if (!drawn)
      return std::unexpected(drawn.error());

    auto scene = std::move(*builder).finish();

    if (!scene)
      return std::unexpected(mapDrawing(scene.error()));

    return Prepared{std::move(*scene), {static_cast<int>(width), static_cast<int>(height)}, baseline};
  } catch (const std::bad_alloc &) {
    return std::unexpected(Error::NO_MEMORY);
  }
}
} // namespace reader_math
