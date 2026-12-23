// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

/** @brief Bounded owned scalar expressions for native mathematical plots. */
namespace reader_expression {
inline constexpr std::size_t MAX_EXPRESSION_BYTES = 512; ///< Maximum input bytes, including whitespace.
inline constexpr std::size_t MAX_NODES = 128;            ///< Maximum owned syntax nodes.
inline constexpr std::size_t MAX_DEPTH = 24;             ///< Maximum syntax height and nested parser descent.
inline constexpr std::size_t MAX_MATH_TEXT = 4096;       ///< Maximum serialized formula bytes.

/** @brief Compilation or serialization failure without a partial result. */
enum class Error {
  INVALID_INPUT, ///< Malformed grammar, non-ASCII input, or nonfinite number.
  UNSUPPORTED,   ///< Unknown identifier or function.
  LIMIT          ///< Input, node, nesting, or serialization capacity exceeded.
};

/** @brief Owned native-math source; copying retains all bytes. */
struct MathText {
  std::array<char, MAX_MATH_TEXT> bytes{}; ///< Formula storage; not necessarily zero terminated.
  std::size_t size{};                      ///< Number of formula bytes.

  /** @brief Borrow the owned serialized formula.
   * @return Formula bytes, valid until this value is changed or destroyed.
   */
  [[nodiscard]] std::string_view view() const noexcept {
    return {bytes.data(), size};
  }
};

namespace detail {
enum class Kind : std::uint8_t {
  NUMBER,
  VARIABLE,
  PI,
  E,
  ADD,
  SUBTRACT,
  MULTIPLY,
  DIVIDE,
  POWER,
  NEGATE,
  SIN,
  COS,
  TAN,
  SQRT,
  ABS,
  EXP,
  LOG
};

struct Node {
  Kind kind{};
  std::uint16_t left{}, right{}, offset{}, length{};
  std::uint8_t height{1};
  bool variable{};
  double number{};
};

class Parser;
} // namespace detail

/** @brief Fixed-capacity syntax tree owning its normalized source and all nodes.
 * No heap storage, callbacks, I/O, or retained caller views are used. Independent
 * copies have independent storage; const operations may run concurrently.
 */
class Expression {
public:
  /** @brief Create an invalid empty value; compile() creates usable expressions. */
  Expression() noexcept = default;

  /** @brief Evaluate the expression with bounded work and no allocation.
   * @param x Finite value of the variable.
   * @return Finite result, or nullopt for invalid state, domain errors, division
   * by zero, nonfinite input, or intermediate overflow. Zero to a nonpositive
   * exponent is a domain error.
   */
  [[nodiscard]] std::optional<double> evaluate(double x) const noexcept;

  /** @brief Conservatively certify finite, defined behavior over a closed interval.
   * @param lo Finite inclusive lower endpoint.
   * @param hi Finite inclusive upper endpoint, at least lo.
   * @return True only when bounded interval arithmetic certifies every node.
   * False also covers inconclusive interval dependency, rounding, or overflow;
   * it does not establish that the mathematical expression is discontinuous.
   * Negative bases require an x-independent integral exponent.
   */
  [[nodiscard]] bool continuous(double lo, double hi) const noexcept;

  /** @brief Serialize the owned AST to the native math command subset.
   * @return Owned formula preserving precedence, or INVALID_INPUT/LIMIT.
   */
  [[nodiscard]] std::expected<MathText, Error> math() const noexcept;

  /** @brief Borrow the normalized source owned by this expression.
   * @return Trimmed source with ASCII whitespace collapsed to single spaces;
   * the view borrows this object and survives neither its mutation nor destruction.
   */
  [[nodiscard]] std::string_view source() const noexcept;

  /** @brief Inspect whether this value has a compiled syntax tree.
   * @return Whether this value was successfully compiled.
   */
  [[nodiscard]] bool valid() const noexcept;

private:
  friend class detail::Parser;
  friend std::expected<Expression, Error> compile(std::string_view) noexcept;
  std::array<detail::Node, MAX_NODES> nodes_{};
  std::array<char, MAX_EXPRESSION_BYTES> source_{};
  std::uint16_t nodeCount_{}, root_{}, sourceSize_{};
};

/** @brief Compile a bounded arithmetic expression without allocation or I/O.
 * @param input Borrowed ASCII source, used only during this call. Supports x,
 * finite decimal/exponent numbers, pi/e, parentheses, + - * / ^, and unary
 * sin/cos/tan/sqrt/abs/exp/log calls. Multiplication must be explicit. Power is
 * right associative and binds above unary signs: -x^2 is -(x^2).
 * @return Independent owned value, or a typed syntax, capability, or limit error.
 */
[[nodiscard]] std::expected<Expression, Error> compile(std::string_view input) noexcept;
} // namespace reader_expression
