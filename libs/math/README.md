# Reader math component

This standalone C++23 target provides bounded semantic parsing and pixel-space layout independent of Reader UI and Markdown. The parent build supplies `portals::drawing`; no terminal or external renderer is required. Inputs are borrowed only during preparation. The returned immutable scene owns its text and font leases, and remains charged to the supplied `SourceBudget`. The output raster is separately charged by the caller's `RasterContext`, which should use the same budget root.

The bounded grammar supports ASCII atoms, groups, fractions, square roots, rectangular matrices, upper and lower indices, four-corner prescripts, integral bounds, \pi, \infty, thin spaces and named functions. See the [Markdown grammar](../../docs/markdown.md#optional-native-graphics-experimental) for syntax and limits. This is not a full LaTeX implementation. Unsupported input and exceeding a configured limit produce typed errors. The syntax-only validator does not check font coverage or available memory.

Build through the parent project with the relevant feature and test options enabled. No source data, generated code or filesystem access is required at runtime. The API is experimental.

`\sin`, `\cos`, `\tan`, `\exp` and `\log` render upright function names with measured argument spacing, including
parenthesized arguments. Plot-title integration is optional in `reader_plot_math`.


## Roots and matrices

`\sqrt{radicand}` draws a square root and an overbar around the complete measured
radicand. The mandatory nonempty group can contain fractions, indices, nested
roots or matrices. Indexed roots (`\sqrt[3]{x}`) are not supported.

The `matrix`, `pmatrix` and `bmatrix` environments arrange nonempty cells into a
rectangular grid. `&` separates cells and `\\` separates rows; the matching
`\end{...}` is mandatory. For example:

```math
A = \begin{bmatrix}1 & x_2 \\ \frac{1}{2} & \sqrt{y}\end{bmatrix}
```

Cells share their row's baseline and are horizontally centered in measured
columns. Row gaps clear the largest ascent/descent, including tall fractions.
Parentheses and square brackets scale to the complete grid height and are drawn
as vector strokes; they do not depend on large delimiter glyphs in the font.
`matrix` has no outer delimiter. A matrix is centered on the measured math axis.

The existing source, syntax-node, depth, width, height and shared-memory limits
also apply to roots and matrices. Row and cell containers count as syntax nodes;
empty cells, ragged rows, mismatched ends, other environments and oversized
geometry return typed errors. No partial or cropped scene is returned. Optional
Markdown integration can therefore keep the original source readable. Successful
scenes retain their own glyph text and fonts; the caller can release the source.

See [the end-to-end example](../../samples/roots-matrices.md).
