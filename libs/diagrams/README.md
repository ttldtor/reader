# Reader diagrams component

This standalone C++23 target provides bounded semantic parsing and pixel-space layout independent of Reader UI and Markdown. The parent build supplies `portals::drawing`; no terminal or external renderer is required. Inputs are borrowed only during preparation. The returned immutable scene owns its text and font leases, and remains charged to the supplied `SourceBudget`. The output raster is separately charged by the caller's `RasterContext`, which should use the same budget root.

This first slice supports only single-line UTF-8 labels separated by `->` in a directed chain. Unsupported input and exceeding a configured limit produce typed errors. The syntax-only validator does not check font coverage or available memory.

Build through the parent project with the relevant feature and test options enabled. No source data, generated code or filesystem access is required at runtime. The API is experimental.
