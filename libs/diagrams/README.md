# Reader diagrams component

This standalone C++23 target provides bounded semantic parsing and pixel-space layout independent of Reader UI and Markdown. The parent build supplies `portals::drawing`; no terminal or external renderer is required. Inputs are borrowed only during preparation. The returned immutable scene owns its text and font leases, and remains charged to the supplied `SourceBudget`. The output raster is separately charged by the caller's `RasterContext`, which should use the same budget root.

The Mermaid frontend accepts one linear chain with unique ASCII identifiers and `-->` arrows, for example:

```mermaid
flowchart LR
  A[Input] --> B[Process] --> C[Output]
```

`graph` is an alias for `flowchart`; `LR` lays out horizontally with a vertical fallback when needed, while `TB` and `TD` select vertical layout. Labels are optional: a bare identifier is its label. Rectangular unquoted labels support ASCII letters, digits, spaces, underscores, periods and hyphens. Quoted rectangular labels support UTF-8, including arrows. The reserved identifier `end`, markup, entities, other node shapes, branches, repeated identifiers, cycles, styles and other Mermaid constructs are rejected rather than interpreted as a different diagram. The direction header must occupy its own line. Semicolons and comments are not supported. Labels cannot span lines. This is a deliberately limited subset, not a full Mermaid implementation.

The legacy C++ chain API also accepts single-line UTF-8 labels separated by `->`. Both APIs enforce configured input, item and layout limits; their syntax validators do not check font coverage or available memory. Unsupported input and exceeded limits return typed errors so the caller can retain the source as a fallback.

Build through the parent project with the relevant feature and test options enabled. No source data, generated code or filesystem access is required at runtime. The API is experimental.

Labels are centered horizontally and vertically by their measured visible glyph bounds. Node sizing still uses advances and the existing padding; leading spaces, side bearings and descenders do not displace visible text from the center. Labels remain single-line and are not wrapped.
