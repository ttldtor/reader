// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <numbers>
#include <reader_expression/reader_expression.hpp>
#include <span>
#include <system_error>

#if defined(READER_EXPRESSION_APPLE_FLOAT_PARSE)
#  pragma push_macro("fast_float")
#  undef fast_float
#  define fast_float reader_expression_fast_float_v9_0_2
#  include <fast_float/fast_float.h>
#  pragma pop_macro("fast_float")
#endif

namespace reader_expression {
namespace {
using detail::Kind;
using detail::Node;
using Index = std::uint16_t;

std::from_chars_result parseDecimal(const char *first, const char *last, double &value) noexcept {
#if defined(READER_EXPRESSION_APPLE_FLOAT_PARSE)
  double parsedValue{};

  const auto parsed = reader_expression_fast_float_v9_0_2::from_chars(
    first, last, parsedValue, reader_expression_fast_float_v9_0_2::chars_format::general);

  if (parsed.ec == std::errc{}) {
    value = parsedValue;
  }

  return {parsed.ptr, parsed.ec};
#else
  return std::from_chars(first, last, value);
#endif
}

bool whitespace(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

bool digit(char c) noexcept {
  return c >= '0' && c <= '9';
}

bool letter(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool integral(double value) noexcept {
  return std::isfinite(value) && std::trunc(value) == value;
}

std::optional<double> scalar(Kind kind, double a, double b = 0) noexcept {
  double result{};

  switch (kind) {
  case Kind::ADD:
    result = a + b;
    break;
  case Kind::SUBTRACT:
    result = a - b;
    break;
  case Kind::MULTIPLY:
    result = a * b;
    break;
  case Kind::DIVIDE:
    if (b == 0)
      return std::nullopt;

    result = a / b;
    break;
  case Kind::POWER:
    if ((a == 0 && b <= 0) || (a < 0 && !integral(b)))
      return std::nullopt;

    result = std::pow(a, b);
    break;
  case Kind::NEGATE:
    result = -a;
    break;
  case Kind::SIN:
    result = std::sin(a);
    break;
  case Kind::COS:
    result = std::cos(a);
    break;
  case Kind::TAN:
    result = std::tan(a);
    break;
  case Kind::SQRT:
    if (a < 0)
      return std::nullopt;

    result = std::sqrt(a);
    break;
  case Kind::ABS:
    result = std::abs(a);
    break;
  case Kind::EXP:
    result = std::exp(a);
    break;
  case Kind::LOG:
    if (a <= 0)
      return std::nullopt;

    result = std::log(a);
    break;
  default:
    return std::nullopt;
  }

  if (!std::isfinite(result))
    return std::nullopt;

  return result;
}

bool binary(Kind kind) noexcept {
  return kind >= Kind::ADD && kind <= Kind::POWER;
}
} // namespace

namespace detail {
// Only syntax nesting descends recursively. Left-associative operators use loops;
// the AST height is checked independently so every later traversal is bounded.
class Parser {
public:
  explicit Parser(Expression &expression) noexcept : expression_(expression), input_(expression.source()) {
  }

  std::expected<Index, Error> parse() noexcept {
    auto root = sum(1);

    if (!root)
      return root;

    skip();

    if (position_ != input_.size())
      return std::unexpected(Error::INVALID_INPUT);

    return root;
  }

private:
  void skip() noexcept {
    while (position_ < input_.size() && whitespace(input_[position_]))
      ++position_;
  }

  bool take(char c) noexcept {
    skip();

    if (position_ == input_.size() || input_[position_] != c)
      return false;

    ++position_;

    return true;
  }

  std::expected<Index, Error> add(Kind kind, Index left = 0, Index right = 0, double number = 0, std::size_t offset = 0,
                                  std::size_t length = 0) noexcept {
    if (expression_.nodeCount_ == MAX_NODES)
      return std::unexpected(Error::LIMIT);

    Node node{.kind = kind,
              .left = left,
              .right = right,
              .offset = static_cast<Index>(offset),
              .length = static_cast<Index>(length),
              .number = number};

    if (kind == Kind::VARIABLE) {
      node.variable = true;
    } else if (kind >= Kind::ADD) {
      node.height = static_cast<std::uint8_t>(expression_.nodes_[left].height + 1);
      node.variable = expression_.nodes_[left].variable;

      if (binary(kind)) {
        node.height = std::max(node.height, static_cast<std::uint8_t>(expression_.nodes_[right].height + 1));
        node.variable = node.variable || expression_.nodes_[right].variable;
      }
    }

    if (node.height > MAX_DEPTH)
      return std::unexpected(Error::LIMIT);

    const auto index = expression_.nodeCount_++;

    expression_.nodes_[index] = node;

    return index;
  }

  std::expected<Index, Error> sum(std::size_t depth) noexcept {
    auto left = product(depth);

    if (!left)
      return left;

    while (true) {
      skip();

      if (position_ == input_.size() || (input_[position_] != '+' && input_[position_] != '-'))
        return left;

      const auto kind = input_[position_++] == '+' ? Kind::ADD : Kind::SUBTRACT;
      auto right = product(depth);

      if (!right)
        return right;

      left = add(kind, *left, *right);

      if (!left)
        return left;
    }
  }

  std::expected<Index, Error> product(std::size_t depth) noexcept {
    auto left = unary(depth);

    if (!left)
      return left;

    while (true) {
      skip();

      if (position_ == input_.size() || (input_[position_] != '*' && input_[position_] != '/'))
        return left;

      const auto kind = input_[position_++] == '*' ? Kind::MULTIPLY : Kind::DIVIDE;
      auto right = unary(depth);

      if (!right)
        return right;

      left = add(kind, *left, *right);

      if (!left)
        return left;
    }
  }

  std::expected<Index, Error> unary(std::size_t depth) noexcept {
    if (depth > MAX_DEPTH)
      return std::unexpected(Error::LIMIT);

    skip();

    if (position_ < input_.size() && (input_[position_] == '+' || input_[position_] == '-')) {
      const bool negative = input_[position_++] == '-';
      auto operand = unary(depth + 1);

      if (!operand || !negative)
        return operand;

      return add(Kind::NEGATE, *operand);
    }

    return power(depth);
  }

  std::expected<Index, Error> power(std::size_t depth) noexcept {
    auto base = primary(depth);

    if (!base || !take('^'))
      return base;

    auto exponent = unary(depth + 1);

    if (!exponent)
      return exponent;

    return add(Kind::POWER, *base, *exponent);
  }

  std::expected<Index, Error> number() noexcept {
    const auto start = position_;
    bool hasDigits = false;

    while (position_ < input_.size() && digit(input_[position_])) {
      ++position_;
      hasDigits = true;
    }

    if (position_ < input_.size() && input_[position_] == '.') {
      ++position_;

      while (position_ < input_.size() && digit(input_[position_])) {
        ++position_;
        hasDigits = true;
      }
    }

    if (!hasDigits)
      return std::unexpected(Error::INVALID_INPUT);

    if (position_ < input_.size() && (input_[position_] == 'e' || input_[position_] == 'E')) {
      ++position_;

      if (position_ < input_.size() && (input_[position_] == '+' || input_[position_] == '-'))
        ++position_;

      const auto exponentStart = position_;

      while (position_ < input_.size() && digit(input_[position_]))
        ++position_;

      if (position_ == exponentStart)
        return std::unexpected(Error::INVALID_INPUT);
    }

    double value{};
    const auto converted = parseDecimal(input_.data() + start, input_.data() + position_, value);

    if (converted.ec != std::errc{} || converted.ptr != input_.data() + position_ || !std::isfinite(value))
      return std::unexpected(Error::INVALID_INPUT);

    return add(Kind::NUMBER, 0, 0, value, start, position_ - start);
  }

  std::expected<Index, Error> identifier(std::size_t depth) noexcept {
    const auto start = position_++;

    while (position_ < input_.size() && letter(input_[position_]))
      ++position_;

    const auto name = input_.substr(start, position_ - start);

    if (name == "x")
      return add(Kind::VARIABLE);

    if (name == "pi")
      return add(Kind::PI, 0, 0, std::numbers::pi);

    if (name == "e")
      return add(Kind::E, 0, 0, std::numbers::e);

    Kind kind{};

    if (name == "sin")
      kind = Kind::SIN;
    else if (name == "cos")
      kind = Kind::COS;
    else if (name == "tan")
      kind = Kind::TAN;
    else if (name == "sqrt")
      kind = Kind::SQRT;
    else if (name == "abs")
      kind = Kind::ABS;
    else if (name == "exp")
      kind = Kind::EXP;
    else if (name == "log")
      kind = Kind::LOG;
    else
      return std::unexpected(Error::UNSUPPORTED);

    if (!take('('))
      return std::unexpected(Error::INVALID_INPUT);

    auto operand = sum(depth + 1);

    if (!operand)
      return operand;

    if (!take(')'))
      return std::unexpected(Error::INVALID_INPUT);

    return add(kind, *operand);
  }

  std::expected<Index, Error> primary(std::size_t depth) noexcept {
    if (depth > MAX_DEPTH)
      return std::unexpected(Error::LIMIT);

    skip();

    if (position_ == input_.size())
      return std::unexpected(Error::INVALID_INPUT);

    if (take('(')) {
      auto result = sum(depth + 1);

      if (!result)
        return result;

      if (!take(')'))
        return std::unexpected(Error::INVALID_INPUT);

      return result;
    }

    if (digit(input_[position_]) || input_[position_] == '.')
      return number();

    if (letter(input_[position_]))
      return identifier(depth);

    return std::unexpected(Error::INVALID_INPUT);
  }

  Expression &expression_;
  std::string_view input_;
  std::size_t position_{};
};
} // namespace detail

std::expected<Expression, Error> compile(std::string_view input) noexcept {
  if (input.size() > MAX_EXPRESSION_BYTES)
    return std::unexpected(Error::LIMIT);

  Expression expression;
  bool pendingSpace = false;

  for (const auto c : input) {
    if (whitespace(c)) {
      pendingSpace = expression.sourceSize_ != 0;
      continue;
    }

    if (static_cast<unsigned char>(c) < 33 || static_cast<unsigned char>(c) > 126)
      return std::unexpected(Error::INVALID_INPUT);

    if (pendingSpace)
      expression.source_[expression.sourceSize_++] = ' ';

    pendingSpace = false;
    expression.source_[expression.sourceSize_++] = c;
  }

  if (expression.sourceSize_ == 0)
    return std::unexpected(Error::INVALID_INPUT);

  detail::Parser parser(expression);
  auto root = parser.parse();

  if (!root)
    return std::unexpected(root.error());

  expression.root_ = *root;

  return expression;
}

std::string_view Expression::source() const noexcept {
  return {source_.data(), sourceSize_};
}

bool Expression::valid() const noexcept {
  return nodeCount_ != 0;
}

std::optional<double> Expression::evaluate(double x) const noexcept {
  if (!valid() || !std::isfinite(x))
    return std::nullopt;

  std::array<double, MAX_NODES> values{};

  for (std::size_t i = 0; i < nodeCount_; ++i) {
    const auto &node = nodes_[i];

    if (node.kind == Kind::VARIABLE) {
      values[i] = x;
    } else if (node.kind <= Kind::E) {
      values[i] = node.number;
    } else {
      auto value = scalar(node.kind, values[node.left], binary(node.kind) ? values[node.right] : 0);

      if (!value)
        return std::nullopt;

      values[i] = *value;
    }
  }

  return values[root_];
}

namespace {
struct Interval {
  double lo{}, hi{};
};

using Range = std::optional<Interval>;
constexpr double INFINITY_VALUE = std::numeric_limits<double>::infinity();

double down(double value) noexcept {
  return std::nextafter(value, -INFINITY_VALUE);
}

double up(double value) noexcept {
  return std::nextafter(value, INFINITY_VALUE);
}

Range range(double lo, double hi, bool widen = true) noexcept {
  if (widen) {
    lo = down(lo);
    hi = up(hi);
  }

  if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi)
    return std::nullopt;

  return Interval{lo, hi};
}

bool containsZero(Interval a) noexcept {
  return a.lo <= 0 && a.hi >= 0;
}

Range multiply(Interval a, Interval b) noexcept {
  const std::array products{a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};

  for (const auto value : products) {
    if (!std::isfinite(value))
      return std::nullopt;
  }

  const auto extremes = std::minmax_element(products.begin(), products.end());

  return range(*extremes.first, *extremes.second);
}

Range divide(Interval a, Interval b) noexcept {
  if (containsZero(b))
    return std::nullopt;

  auto reciprocal = range(1 / b.hi, 1 / b.lo);

  if (!reciprocal)
    return std::nullopt;

  return multiply(a, *reciprocal);
}

bool tanPole(double lo, double hi) noexcept {
  // tan poles become integer crossings in x/pi + 1/2. Enclose pi as well
  // as each arithmetic step; intervals too large to resolve fail closed.
  const Interval pi{down(std::numbers::pi), up(std::numbers::pi)};
  auto quotient = divide({lo, hi}, pi);

  if (!quotient)
    return true;

  auto translated = range(quotient->lo + 0.5, quotient->hi + 0.5);

  return !translated || std::ceil(translated->lo) <= std::floor(translated->hi);
}

bool containsPeriodicPoint(Interval phase, double offset) noexcept {
  const auto shifted = range(phase.lo - offset, phase.hi - offset);

  return !shifted || std::ceil(shifted->lo) <= std::floor(shifted->hi);
}

Range trigonometricRange(Kind kind, Interval argument) noexcept {
  // Extrema repeat at fixed fractional phases of x/(2*pi). Enclose the
  // period and every phase operation so uncertain extrema are included.
  const auto period = range(2 * down(std::numbers::pi), 2 * up(std::numbers::pi));

  if (!period)
    return Interval{-1, 1};

  const auto phase = divide(argument, *period);

  if (!phase)
    return Interval{-1, 1};

  const auto phaseWidth = up(phase->hi - phase->lo);

  // A full period needs both extrema. If a quarter-period shift is no
  // longer distinguishable, endpoint-based narrowing cannot be justified.
  if (!std::isfinite(phaseWidth) || phaseWidth >= 1 || phase->lo + 0.25 == phase->lo || phase->hi + 0.25 == phase->hi)
    return Interval{-1, 1};

  const bool sine = kind == Kind::SIN;
  const auto left = sine ? std::sin(argument.lo) : std::cos(argument.lo);
  const auto right = sine ? std::sin(argument.hi) : std::cos(argument.hi);
  auto result = range(std::min(left, right), std::max(left, right));

  if (!result)
    return Interval{-1, 1};

  result->lo = std::max(-1.0, result->lo);
  result->hi = std::min(1.0, result->hi);

  if (containsPeriodicPoint(*phase, sine ? 0.25 : 0.0))
    result->hi = 1;

  if (containsPeriodicPoint(*phase, sine ? -0.25 : 0.5))
    result->lo = -1;

  return result;
}

Range powers(Interval a, Interval b, std::optional<double> constantExponent) noexcept {
  if (a.lo < 0) {
    if (!constantExponent || !integral(*constantExponent))
      return std::nullopt;

    const auto exponent = *constantExponent;

    if (containsZero(a) && exponent <= 0)
      return std::nullopt;

    const auto left = scalar(Kind::POWER, a.lo, exponent);
    const auto right = scalar(Kind::POWER, a.hi, exponent);

    if (!left || !right)
      return std::nullopt;

    const bool even = std::fmod(std::abs(exponent), 2) == 0;
    const bool minimumAtZero = even && exponent > 0 && containsZero(a);
    const auto lower = minimumAtZero ? 0 : std::min(*left, *right);
    auto result = range(lower, std::max(*left, *right));

    if (result && minimumAtZero)
      result->lo = 0;

    return result;
  }

  if (a.lo == 0 && b.lo <= 0)
    return std::nullopt;

  // Over nonnegative bases, extrema lie at rectangle corners in
  // (log(base), exponent); the zero endpoint is allowed only for b > 0.
  const std::array values{scalar(Kind::POWER, a.lo, b.lo), scalar(Kind::POWER, a.lo, b.hi),
                          scalar(Kind::POWER, a.hi, b.lo), scalar(Kind::POWER, a.hi, b.hi)};
  double lower = INFINITY_VALUE;
  double upper = -INFINITY_VALUE;

  for (const auto value : values) {
    if (!value)
      return std::nullopt;

    lower = std::min(lower, *value);
    upper = std::max(upper, *value);
  }

  auto result = range(lower, upper);

  if (result)
    result->lo = std::max(0.0, result->lo);

  return result;
}

Range unaryRange(Kind kind, Interval a) noexcept {
  switch (kind) {
  case Kind::NEGATE:
    return range(-a.hi, -a.lo, false);
  case Kind::SIN:
  case Kind::COS:
    return trigonometricRange(kind, a);
  case Kind::TAN:
    if (tanPole(a.lo, a.hi))
      return std::nullopt;

    return range(std::tan(a.lo), std::tan(a.hi));
  case Kind::SQRT: {
    if (a.lo < 0)
      return std::nullopt;

    auto result = range(std::sqrt(a.lo), std::sqrt(a.hi));

    if (result)
      result->lo = std::max(0.0, result->lo);

    return result;
  }
  case Kind::ABS:
    if (containsZero(a))
      return range(0, std::max(-a.lo, a.hi), false);

    return range(std::min(std::abs(a.lo), std::abs(a.hi)), std::max(std::abs(a.lo), std::abs(a.hi)), false);
  case Kind::EXP: {
    auto result = range(std::exp(a.lo), std::exp(a.hi));

    if (result)
      result->lo = std::max(0.0, result->lo);

    return result;
  }
  case Kind::LOG:
    if (a.lo <= 0)
      return std::nullopt;

    return range(std::log(a.lo), std::log(a.hi));
  default:
    return std::nullopt;
  }
}

Range binaryRange(Kind kind, Interval a, Interval b, std::optional<double> constantExponent) noexcept {
  switch (kind) {
  case Kind::ADD:
    return range(a.lo + b.lo, a.hi + b.hi);
  case Kind::SUBTRACT:
    return range(a.lo - b.hi, a.hi - b.lo);
  case Kind::MULTIPLY:
    return multiply(a, b);
  case Kind::DIVIDE:
    return divide(a, b);
  case Kind::POWER:
    return powers(a, b, constantExponent);
  default:
    return std::nullopt;
  }
}
} // namespace

bool Expression::continuous(double lo, double hi) const noexcept {
  if (!valid() || !std::isfinite(lo) || !std::isfinite(hi) || lo > hi)
    return false;

  std::array<Interval, MAX_NODES> intervals{};
  std::array<double, MAX_NODES> constants{};

  for (std::size_t i = 0; i < nodeCount_; ++i) {
    const auto &node = nodes_[i];

    if (node.kind == Kind::VARIABLE) {
      intervals[i] = {lo, hi};
      continue;
    }

    if (node.kind <= Kind::E) {
      constants[i] = node.number;
      intervals[i] = {node.number, node.number};

      if (node.kind == Kind::PI || node.kind == Kind::E)
        intervals[i] = {down(node.number), up(node.number)};

      continue;
    }

    if (!node.variable) {
      auto value = scalar(node.kind, constants[node.left], binary(node.kind) ? constants[node.right] : 0);

      if (!value)
        return false;

      constants[i] = *value;
    }

    Range result;

    if (binary(node.kind)) {
      std::optional<double> exponent;

      if (!nodes_[node.right].variable)
        exponent = constants[node.right];

      result = binaryRange(node.kind, intervals[node.left], intervals[node.right], exponent);
    } else {
      result = unaryRange(node.kind, intervals[node.left]);
    }

    if (!result)
      return false;

    intervals[i] = *result;
  }

  return true;
}

namespace {
int precedence(Kind kind) noexcept {
  switch (kind) {
  case Kind::ADD:
  case Kind::SUBTRACT:
    return 1;
  case Kind::MULTIPLY:
    return 2;
  case Kind::NEGATE:
    return 3;
  case Kind::POWER:
    return 4;
  default:
    return 5;
  }
}

class Serializer {
public:
  Serializer(std::span<const Node> nodes, std::string_view source) noexcept : nodes_(nodes), source_(source) {
  }

  std::expected<MathText, Error> serialize(Index root) noexcept {
    if (!node(root, 1))
      return std::unexpected(Error::LIMIT);

    return text_;
  }

private:
  bool append(std::string_view part) noexcept {
    if (part.size() > MAX_MATH_TEXT - text_.size)
      return false;

    std::copy(part.begin(), part.end(), text_.bytes.begin() + text_.size);
    text_.size += part.size();

    return true;
  }

  bool operand(Index index, int minimum, std::size_t depth) noexcept {
    const bool parentheses = precedence(nodes_[index].kind) < minimum;

    return (!parentheses || append("(")) && node(index, depth) && (!parentheses || append(")"));
  }

  bool node(Index index, std::size_t depth) noexcept {
    if (depth > MAX_DEPTH || index >= nodes_.size())
      return false;

    const auto &value = nodes_[index];
    const auto childDepth = depth + 1;

    switch (value.kind) {
    case Kind::NUMBER: {
      const auto token = source_.substr(value.offset, value.length);
      const auto exponent = token.find_first_of("eE");

      if (exponent == std::string_view::npos)
        return append(token);

      return append("(") && append(token.substr(0, exponent)) && append("*10^{") &&
             append(token.substr(exponent + 1)) && append("})");
    }
    case Kind::VARIABLE:
      return append("x");
    case Kind::PI:
      return append("\\pi ");
    case Kind::E:
      return append("e");
    case Kind::DIVIDE:
      return append("\\frac{") && node(value.left, childDepth) && append("}{") && node(value.right, childDepth) &&
             append("}");
    case Kind::POWER:
      return operand(value.left, 5, childDepth) && append("^{") && node(value.right, childDepth) && append("}");
    case Kind::NEGATE:
      return append("-") && operand(value.left, 4, childDepth);
    case Kind::ADD:
      return operand(value.left, 1, childDepth) && append("+") && operand(value.right, 1, childDepth);
    case Kind::SUBTRACT:
      return operand(value.left, 1, childDepth) && append("-") && operand(value.right, 2, childDepth);
    case Kind::MULTIPLY:
      return operand(value.left, 2, childDepth) && append("*") && operand(value.right, 2, childDepth);
    default:
      break;
    }

    std::string_view function;

    switch (value.kind) {
    case Kind::SIN:
      function = "\\sin";
      break;
    case Kind::COS:
      function = "\\cos";
      break;
    case Kind::TAN:
      function = "\\tan";
      break;
    case Kind::SQRT:
      function = "sqrt";
      break;
    case Kind::ABS:
      function = "abs";
      break;
    case Kind::EXP:
      function = "\\exp";
      break;
    case Kind::LOG:
      function = "\\log";
      break;
    default:
      return false;
    }

    return append(function) && append("(") && node(value.left, childDepth) && append(")");
  }

  std::span<const Node> nodes_;
  std::string_view source_;
  MathText text_;
};
} // namespace

std::expected<MathText, Error> Expression::math() const noexcept {
  if (!valid())
    return std::unexpected(Error::INVALID_INPUT);

  Serializer serializer(std::span(nodes_.data(), nodeCount_), source());

  return serializer.serialize(root_);
}
} // namespace reader_expression
