# Reader diagrams component

This standalone C++23 target provides bounded semantic parsing and pixel-space layout independent of Reader UI and Markdown. The parent build supplies `portals::drawing`; no terminal or external renderer is required. Inputs are borrowed only during preparation. The returned immutable scene owns its text and font leases, and remains charged to the supplied `SourceBudget`. The output raster is separately charged by the caller's `RasterContext`, which should use the same budget root.

## Supported Mermaid subset

The Mermaid frontend accepts a single rooted directed tree with rectangular nodes, including a linear chain:

```mermaid
flowchart LR
  R[Library] --> A[Fiction]
  R --> B[Science]
  A --> C[Novel]
  A --> D[Stories]
```

`graph` is an alias for `flowchart`. The direction header occupies its own line. `LR` requests left-to-right layout; `TB` and `TD` request top-to-bottom layout. One edge chain or standalone node declaration occupies each subsequent nonempty line. Chains may continue across a newline before or after an arrow. Edges use `-->` only. Separate declarations, forward references and repeated references to the same identifier are supported:

```mermaid
flowchart TB
  C[Stories]
  A[Library] --> B[Fiction] --> C
  A --> D[Science]
```

Identifiers are ASCII letters or underscores followed by letters, underscores or digits. An identifier without an explicit label is displayed as its own label until a rectangular label is declared. Repeated explicit labels for one identifier must match exactly. Labels remain single-line. Unquoted rectangular labels support ASCII letters, digits, spaces, underscores, periods and hyphens. Quoted rectangular labels support UTF-8, including arrows; existing markup and escape restrictions still apply. Font coverage is checked when preparing the scene.

The graph must have exactly one root and every other node exactly one parent, with every node reachable from the root. Cycles, shared children, duplicate edges, disconnected nodes and conflicting explicit labels return typed errors. The reserved identifier `end`, `&` branch shorthand, comments, semicolons, markup, entities, other shapes, edge labels, styles and other Mermaid constructs remain unsupported. This is a limited native subset, not a full Mermaid implementation.

## Layout and limits

Labels are centered horizontally and vertically by their measured visible glyph bounds. Node sizing uses advances and padding; leading spaces, side bearings and descenders do not displace visible text from the center. Labels are not wrapped or truncated.

Branching trees use nonoverlapping subtree spans, uniform level spacing and orthogonal arrow connectors. Sibling order follows edge declaration order. Layout first tries the requested direction. A left-to-right tree that does not fit tries top-to-bottom placement. If layered placement cannot fit, a compact indented top-to-bottom tree stacks nodes in preorder and preserves every edge using connector rails outside descendant rectangles. Very long labels, very deep trees or large output can still exceed the configured pixel bounds; preparation then returns `LIMIT` without dropping nodes or publishing a partial scene. Linear trees preserve the earlier chain layout.

The existing maximum is 128 distinct nodes, additionally restricted by `Options::maxItems`, source-byte limits, output pixel limits and the shared memory budget. Repeated references do not consume additional distinct-node capacity. Syntax validation allocates no heap memory. Preparation charges transient workspace and scene resources to the supplied budget; cancellation and errors release temporary credits. No source views escape in the prepared result.

The legacy C++ chain API also accepts single-line UTF-8 labels separated by `->`. Both APIs enforce configured input, item and layout limits; syntax validators do not check font coverage or available memory. Unsupported input and exceeded limits return typed errors so the caller can retain the source as a fallback.

Build through the parent project with the relevant feature and test options enabled. No source data, generated code or filesystem access is required at runtime. The API is experimental.
