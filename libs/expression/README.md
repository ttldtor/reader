# Reader expression component

`reader_expression` is a dependency-free C++23 scalar expression component.
`Expression` owns its source and fixed-capacity syntax tree. Compilation,
evaluation, interval checks and formula serialization do not allocate, perform
I/O, or retain caller storage. Copies and moves remain independently usable.

```cpp
#include <reader_expression/reader_expression.hpp>

auto expression = reader_expression::compile("1/(1+x^2)");
if (expression && expression->continuous(-6, 6)) {
  auto y = expression->evaluate(0.5); // 0.8
  auto formula = expression->math(); // \\frac{1}{1+x^{2}}
}
```

The grammar accepts finite decimal numbers (including `.5`, `1.`, `2e-3`),
`x`, `pi`, `e`, parentheses, explicit `+ - * / ^`, unary signs, and the
single-argument functions `sin`, `cos`, `tan`, `sqrt`, `abs`, `exp`, and
`log` (natural logarithm). Names are case sensitive. Power is right associative
and binds more tightly than unary signs: `-x^2` means `-(x^2)`, `2^-2` is
`0.25`, and `2^3^2` is `512`. Implicit multiplication, unknown names, assignments,
multiple arguments, non-ASCII input and trailing tokens are rejected.
Out-of-range floating-point literals are rejected, including underflow reported
by `std::from_chars`.

The bounds are public constants: 512 input bytes including whitespace, 128 AST
nodes, 24 AST levels and nested parser descents, and 4096 formula bytes.
Left-associative chains use loops during parsing; nested syntax is guarded
before recursive descent. Evaluation and interval propagation visit each node
once in child-before-parent order. Serialization descends only through the
already bounded AST. Whitespace normalization trims exterior whitespace and
collapses internal ASCII whitespace to one space without joining tokens.
`source()` and `MathText::view()` borrow their owning objects; returned
`Expression` and `MathText` values themselves own all retained data.

Compilation reports `INVALID_INPUT` for malformed grammar or unrepresentable
numbers, `UNSUPPORTED` for unknown identifiers, and `LIMIT` for exhausted
bounds. An empty default expression is invalid. Evaluation returns `nullopt`
for nonfinite input, any intermediate nonfinite result, division by zero,
negative square-root arguments, nonpositive logarithm arguments, or invalid
real powers. Zero to a nonpositive power is rejected, including `0^0`.
Constants and elementary functions use the standard library's floating-point
values; no symbolic simplification or cancellation is performed.

`continuous(lo, hi)` certifies an inclusive finite interval by conservative
interval propagation, rather than checking only sample coordinates. Every
arithmetic endpoint is expanded with `std::nextafter`; `pi` and `e` are also
enclosed. Sine and cosine use outward-expanded endpoint values and include
any possible interior extrema detected in the enclosed `x/(2*pi)` phase.
Broad intervals, failed phase arithmetic, or phase values too large to resolve
quarter-period shifts retain the full `[-1,1]` range. This certifies safe
reciprocal branches such as `1/sin(x)` over `[0.5,1]` without overlooking
interior peaks or zero crossings. Tangent rejects every
integer crossing in the enclosed `x/pi+1/2` range, including unresolved large
arguments. Division rejects denominator intervals containing zero; square root
requires nonnegative arguments, and logarithm requires strictly positive ones.
Negative power bases require a structurally x-independent integral exponent;
nonpositive powers cannot include a zero base. Overflow or nonfinite interval
endpoints fail closed. Elementary endpoint functions use the platform math
library with outward endpoint expansion; this is not a formally verified
arbitrary-precision arithmetic package.

False negatives are deliberate: `1/(x-x+1)` over `[0,2]` cannot be certified
because ordinary interval arithmetic loses repeated-variable correlation.
Unresolved large trigonometric inputs, narrow neighborhoods of poles, and intervals near
floating-point overflow may also be refused. A false result means "not
certified", not "known discontinuous". Consumers must not connect samples
across an interval that was refused, even if its endpoint values are finite.

`math()` serializes the AST, not user-supplied markup. It preserves grouping
with parentheses, uses `\\frac` and superscripts, emits scientific numbers as
`(mantissa*10^{exponent})`, and uses the native math names `\\sin`, `\\cos`,
`\\tan`, `\\exp`, `\\log`, and `\\pi`. `sqrt(...)` and `abs(...)` are ordinary
function notation; no radical command is emitted. The caller adds labels such
as `y=`. The serialized value owns its storage independently of the expression.

The parent Reader build adds this directory and links `reader_expression`.
The component may also be configured separately:

```powershell
cmake -S libs/expression -B .work/expression -DREADER_BUILD_TESTS=ON
cmake --build .work/expression --config Debug
ctest --test-dir .work/expression -C Debug --output-on-failure
```

The `reader.expression` CTest case covers numerical references, precedence,
malformed syntax, exact capacity bounds, owned copies, formula grouping,
undefined domains, unsampled reciprocal and tangent poles, and conservative
overflow rejection. Public API declarations carry Doxygen contracts and are
included by the parent project's API documentation configuration.
