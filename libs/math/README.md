# Reader math component

This standalone C++23 target provides bounded semantic parsing and pixel-space layout independent of Reader UI and Markdown. The parent build supplies `portals::drawing`; no terminal or external renderer is required. Inputs are borrowed only during preparation. The returned immutable scene owns its text and font leases, and remains charged to the supplied `SourceBudget`. The output raster is separately charged by the caller's `RasterContext`, which should use the same budget root.

The bounded grammar supports ASCII atoms, groups, fractions, upper and lower indices, four-corner prescripts, integral bounds, \pi, \infty, thin spaces and named functions. See the [Markdown grammar](../../docs/markdown.md#optional-native-graphics-experimental) for syntax and limits. This is not a full LaTeX implementation. Unsupported input and exceeding a configured limit produce typed errors. The syntax-only validator does not check font coverage or available memory.

Build through the parent project with the relevant feature and test options enabled. No source data, generated code or filesystem access is required at runtime. The API is experimental.

`\sin`, `\cos`, `\tan`, `\exp` and `\log` render upright function names with measured argument spacing, including
parenthesized arguments. Plot-title integration is optional in `reader_plot_math`.
