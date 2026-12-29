// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numbers>
// POSIX headers may define MAX_INPUT before this standalone public header.
#ifndef MAX_INPUT
#  define MAX_INPUT 255
#endif
constexpr auto CALLER_INPUT_LIMIT = MAX_INPUT;
#include <reader_expression/reader_expression.hpp>
static_assert(MAX_INPUT == CALLER_INPUT_LIMIT, "the caller macro must remain intact");
static_assert(reader_expression::MAX_EXPRESSION_BYTES == 512);
#undef MAX_INPUT
#include <string>
#include <utility>

namespace subject = reader_expression;

namespace {
void check(bool value, const char *message) {
  if (!value) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

subject::Expression expression(std::string_view source) {
  auto result = subject::compile(source);

  if (!result) {
    std::cerr << "Compilation failed for: " << source << '\n';
    std::exit(1);
  }

  return *result;
}

void close(double actual, double expected, const char *message) {
  check(std::abs(actual - expected) <= 1e-12 * std::max(1.0, std::abs(expected)), message);
}

void value(std::string_view source, double x, double expected) {
  const auto result = expression(source).evaluate(x);

  check(result.has_value(), "expected finite expression result");
  close(*result, expected, "expression differs from numerical reference");
}

void failure(std::string_view source, subject::Error error) {
  const auto result = subject::compile(source);

  check(!result && result.error() == error, "expected typed compilation failure");
}

std::string balanced(unsigned levels) {
  if (levels == 0)
    return "x";

  const auto child = balanced(levels - 1);

  return "(" + child + "+" + child + ")";
}

void arithmetic() {
  value("1+2*3", 0, 7);
  value("(1+2)*3", 0, 9);
  value("8/4/2", 0, 1);
  value("1-2-3", 0, -4);
  value("-x^2", 3, -9);
  value("(-x)^2", 3, 9);
  value("2^-2", 0, 0.25);
  value("2^3^2", 0, 512);
  value("-2^-2", 0, -0.25);
  value("2^--2", 0, 4);
  value("+.5 + 1. + 2e-2 + 3E+1", 0, 31.52);
  value("pi+e", 0, std::numbers::pi + std::numbers::e);
  value("x^(2+1)", -2, -8);
}

void decimalLiterals() {
  const std::array<std::pair<std::string_view, std::uint64_t>, 9> cases{
    {{"0", 0x0000000000000000ULL},
     {"-0", 0x8000000000000000ULL},
     {".125", 0x3fc0000000000000ULL},
     {"1.e2", 0x4059000000000000ULL},
     {"2.2250738585072014e-308", 0x0010000000000000ULL},
     {"4.9406564584124654e-324", 0x0000000000000001ULL},
     {"1.7976931348623157e308", 0x7fefffffffffffffULL},
     {"1.00000000000000011102230246251565404236316680908203125", 0x3ff0000000000000ULL},
     {"1.00000000000000033306690738754696212708950042724609375", 0x3ff0000000000002ULL}}};

  for (const auto &[source, expected] : cases) {
    const auto parsed = expression(source).evaluate(0);

    check(parsed && std::bit_cast<std::uint64_t>(*parsed) == expected,
          "decimal literals preserve exact binary rounding and signed zero");
  }

  for (const auto source : {"1e309", "1e-9999", "2.4703282292062327e-324", "1e+", "1.25tail", "0x1p2"}) {
    failure(source, subject::Error::INVALID_INPUT);
  }
}

void functions() {
  using Function = double (*)(double);
  const std::array<std::pair<std::string_view, Function>, 8> cases{{{"sin(x)", static_cast<Function>(std::sin)},
                                                                    {"cos(x)", static_cast<Function>(std::cos)},
                                                                    {"tan(x)", static_cast<Function>(std::tan)},
                                                                    {"sqrt(x)", static_cast<Function>(std::sqrt)},
                                                                    {"abs(x)", static_cast<Function>(std::abs)},
                                                                    {"exp(x)", static_cast<Function>(std::exp)},
                                                                    {"log(x)", static_cast<Function>(std::log)},
                                                                    {"sin(cos(x))", nullptr}}};

  for (const auto &[source, reference] : cases) {
    for (const auto x : {0.125, 0.5, 1.0, 2.0})
      value(source, x, reference ? reference(x) : std::sin(std::cos(x)));
  }

  value("abs(x)", -2, 2);
  value("sqrt(x^2)", -2, 2);
  value("sin(x)^2+cos(x)^2", 0.75, 1);

  for (const auto source :
       {"1/0", "sqrt(-1)", "log(0)", "log(-1)", "(-1)^0.5", "0^0", "0^-1", "exp(1000)", "1e308*2", "1e308+1e308"})
    check(!expression(source).evaluate(0), "domain or intermediate overflow rejected");

  const auto variable = expression("x");

  check(!variable.evaluate(std::numeric_limits<double>::infinity()), "infinite variable rejected");
  check(!variable.evaluate(std::numeric_limits<double>::quiet_NaN()), "NaN variable rejected");
}

void continuity() {
  check(expression("1/(1+x^2)").continuous(-6, 6), "bounded reciprocal quadratic certified");
  check(expression("x^2").continuous(-3, 3), "even integral power across zero certified");
  check(expression("x^(2+1)").continuous(-3, 3), "constant integral expression exponent certified");
  check(expression("x^-2").continuous(-3, -1), "negative power away from zero certified");
  check(!expression("x^-2").continuous(-1, 1), "negative power pole rejected");
  check(!expression("x^0").continuous(0, 1), "zero to zero rejected");
  check(!expression("x^0.5").continuous(-1, 1), "fractional power negative domain rejected");
  check(!expression("x^x").continuous(-2, -1), "negative base with variable exponent rejected");
  check(expression("x^x").continuous(1, 2), "positive base with variable exponent certified");
  check(expression("sqrt(x)").continuous(0, 1), "square root zero boundary certified");
  check(expression("sqrt(x^2)").continuous(-2, 2), "nonnegative power bound retained");
  check(!expression("sqrt(x)").continuous(-0.1, 1), "square root undefined interval rejected");
  check(expression("log(x)").continuous(0.1, 2), "positive log certified");
  check(!expression("log(x)").continuous(0, 2), "log zero boundary rejected");
  check(!expression("1/(x-.125)").continuous(0, 0.25), "unsampled interior pole rejected");
  check(expression("1/(x-.125)").continuous(0.2, 0.3), "division away from pole certified");
  check(!expression("1/(x-.125)").continuous(0.125, 0.25), "endpoint pole rejected");
  check(expression("sin(x)").continuous(-1e308, 1e308), "sine large domain certified");
  check(expression("cos(x)").continuous(-1e308, 1e308), "cosine large domain certified");
  check(expression("abs(x)").continuous(-2, 2), "continuous cusp certified");
  check(expression("exp(x)").continuous(-2, 2), "bounded exponential certified");
  check(!expression("exp(x)").continuous(0, 1000), "exponential overflow rejected");
  check(!expression("1e308*x").continuous(0.5, 2), "interval product overflow rejected");
  check(!expression("1e308+1e308").continuous(0, 1), "constant overflow rejected");
  check(!expression("1e308/1e-308").continuous(0, 1), "quotient overflow rejected");
  check(!expression("1/(x-x+1)").continuous(0, 2), "dependency ambiguity fails closed");
  check(!expression("x").continuous(2, 1), "reversed interval rejected");
  check(!expression("x").continuous(0, std::numeric_limits<double>::infinity()), "nonfinite interval rejected");
  check(expression("x").continuous(1, 1), "closed singleton accepted");

  const auto tangent = expression("tan(x)");
  const auto pole = std::numbers::pi / 2;

  check(tangent.continuous(-1, 1), "tangent within one branch certified");
  check(tangent.continuous(1.6, 2), "tangent next branch certified");
  check(!tangent.continuous(1, 2), "positive tangent pole rejected");
  check(!tangent.continuous(-2, -1), "negative tangent pole rejected");
  check(!tangent.continuous(102, 103), "translated tangent pole rejected");
  check(tangent.continuous(100, 101), "translated tangent branch certified");
  check(!tangent.continuous(pole, pole), "rounded tangent pole singleton rejected");
  check(!tangent.continuous(std::nextafter(pole, 0.0), std::nextafter(pole, 2.0)),
        "adjacent floating endpoints cannot hide pole");
  check(!tangent.continuous(1e300, 1e300), "unresolved large tangent argument fails closed");
}

void trigonometricContinuity() {
  check(expression("1/sin(x)").continuous(0.5, 1), "positive reciprocal sine branch certified");
  check(expression("1/sin(x)").continuous(-1, -0.5), "negative reciprocal sine branch certified");
  check(!expression("1/sin(x)").continuous(-0.1, 0.1), "reciprocal sine zero crossing rejected");
  check(!expression("1/sin(x)").continuous(0, 1), "reciprocal sine zero endpoint rejected");
  check(expression("1/cos(x)").continuous(0.5, 1), "positive reciprocal cosine branch certified");
  check(expression("1/cos(x)").continuous(-0.5, 0.5), "reciprocal cosine across positive maximum certified");
  check(expression("1/cos(x)").continuous(2, 3), "negative reciprocal cosine branch certified");
  check(!expression("1/cos(x)").continuous(1, 2), "reciprocal cosine zero crossing rejected");
  check(!expression("1/(sin(x)-.99)").continuous(1.3, 1.8), "interior sine maximum included");
  check(!expression("1/(sin(x)+.99)").continuous(-1.8, -1.3), "interior sine minimum included");
  check(!expression("1/(cos(x)-.99)").continuous(-0.2, 0.2), "interior cosine maximum included");
  check(!expression("1/(cos(x)+.99)").continuous(2.9, 3.4), "interior cosine minimum included");

  const auto shiftedSinePeak = 20.5 * std::numbers::pi;
  const auto shiftedCosinePeak = 20 * std::numbers::pi;
  const auto sineZero = std::numbers::pi;
  const auto cosineZero = std::numbers::pi / 2;

  check(!expression("1/(sin(x)-.99)").continuous(shiftedSinePeak - 0.2, shiftedSinePeak + 0.2),
        "translated sine maximum included");
  check(!expression("1/(cos(x)-.99)").continuous(shiftedCosinePeak - 0.2, shiftedCosinePeak + 0.2),
        "translated cosine maximum included");
  check(!expression("1/sin(x)").continuous(std::nextafter(sineZero, 0.0), std::nextafter(sineZero, 4.0)),
        "adjacent floating endpoints cannot hide sine zero");
  check(!expression("1/cos(x)").continuous(std::nextafter(cosineZero, 0.0), std::nextafter(cosineZero, 2.0)),
        "adjacent floating endpoints cannot hide cosine zero");

  for (const auto source : {"1/sin(x)", "1/cos(x)"}) {
    check(!expression(source).continuous(-100, 100), "broad trigonometric interval retains full range");
    check(!expression(source).continuous(1e300, 1e300), "unresolved large trigonometric phase retains full range");
  }
}

void grammarAndBounds() {
  for (const auto source : {"",     " ",   "()",   "x+",     "*x",      "1//2",     "2**3", "2^^3", "2x",
                            "2(x)", "x x", "1 2",  "sin x",  "sin()",   "sin(x,x)", "(x",   "x)",   "1e",
                            "1e-",  ".",   "1..2", "1e9999", "1e-9999", "x=1",      "x;1",  "x_1",  "\xCF\x80"})
    failure(source, subject::Error::INVALID_INPUT);

  for (const auto source : {"y", "s in(x)", "pow(x)", "atan(x)", "SIN(x)", "nan", "inf"})
    failure(source, subject::Error::UNSUPPORTED);

  failure(std::string(subject::MAX_EXPRESSION_BYTES + 1, 'x'), subject::Error::LIMIT);
  check(subject::compile(std::string(subject::MAX_EXPRESSION_BYTES - 1, ' ') + "x").has_value(),
        "inclusive byte capacity accepted");

  const auto nested = std::string(subject::MAX_DEPTH - 1, '(') + "x" + std::string(subject::MAX_DEPTH - 1, ')');

  check(subject::compile(nested).has_value(), "inclusive parser nesting bound accepted");
  failure("(" + nested + ")", subject::Error::LIMIT);
  failure(std::string(subject::MAX_DEPTH, '-') + "x", subject::Error::LIMIT);

  std::string chain = "x";

  for (std::size_t i = 1; i < subject::MAX_DEPTH; ++i)
    chain += "+x";

  check(subject::compile(chain).has_value(), "inclusive AST height accepted");
  failure(chain + "+x", subject::Error::LIMIT);

  const auto tree = balanced(6);

  check(subject::compile("sin(" + tree + ")").has_value(), "inclusive node capacity accepted");
  failure("sin(sin(" + tree + "))", subject::Error::LIMIT);
}

void ownershipAndMath() {
  subject::Expression invalid;

  check(!invalid.valid() && !invalid.evaluate(0) && !invalid.continuous(0, 1), "empty expression is invalid");
  check(!invalid.math() && invalid.math().error() == subject::Error::INVALID_INPUT, "empty serialization rejected");

  std::string source = " \t sin( x ) + 2e-2 \n";
  auto original = expression(source);
  auto copy = original;

  std::fill(source.begin(), source.end(), '?');
  original = {};
  check(copy.valid() && copy.source() == "sin( x ) + 2e-2", "copy owns normalized source");
  close(*copy.evaluate(0.5), std::sin(0.5) + 0.02, "copy owns its numeric tokens and AST");

  auto moved = std::move(copy);
  auto formula = moved.math();

  check(formula.has_value() && formula->view().find("\\sin(x)") != std::string_view::npos,
        "moved expression serializes retained source");

  auto formulaCopy = *formula;

  formula->bytes.fill('?');
  check(formulaCopy.view().find("\\sin(x)") != std::string_view::npos, "formula copy owns bytes");

  const std::array<std::pair<std::string_view, std::string_view>, 10> formulas{{{"-x^2", "-x^{2}"},
                                                                                {"(-x)^2", "(-x)^{2}"},
                                                                                {"2^3^2", "2^{3^{2}}"},
                                                                                {"2^-2", "2^{-2}"},
                                                                                {"(x+1)*x", "(x+1)*x"},
                                                                                {"x-(x+x)", "x-(x+x)"},
                                                                                {"1/(1+x^2)", "\\frac{1}{1+x^{2}}"},
                                                                                {"sqrt(x)+abs(x)", "sqrt(x)+abs(x)"},
                                                                                {"1e-6", "(1*10^{-6})"},
                                                                                {"1e-6^2", "(1*10^{-6})^{2}"}}};

  for (const auto &[input, expected] : formulas) {
    const auto text = expression(input).math();

    check(text && text->view() == expected, "formula preserves arithmetic meaning");
  }

  const auto large = expression("sin(" + balanced(6) + ")").math();

  check(large && large->size <= subject::MAX_MATH_TEXT, "maximum node tree serializes within capacity");
}
} // namespace

int main() {
  arithmetic();
  decimalLiterals();
  functions();
  continuity();
  trigonometricContinuity();
  grammarAndBounds();
  ownershipAndMath();
  std::cout << "bounded expression checks passed\n";
}
