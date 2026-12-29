# Native Mermaid trees

These diagrams are parsed and laid out by the reusable C++ component. No JavaScript or external rendering program is required.

## A library with two branches

The tree has one root and four children at two different levels. Wide windows use the requested left-to-right layout. Narrow windows rearrange the same nodes vertically or as an indented tree without losing labels or connections.

```mermaid
flowchart LR
  R[Library] --> A[Fiction]
  R --> B[Science]
  A --> C[Novel]
  A --> D[Stories]
```

The words Fiction and Science are siblings. Novel and Stories belong only to Fiction.

## A top-to-bottom reading workflow

References can reuse identifiers; each identifier still describes one node. An explicit label can be declared before its edges.

```mermaid
flowchart TB
  O[Open book]
  L[Library] --> S[Search]
  L --> D[Downloads]
  S --> O
  D --> I[Inspect details]
```

Search leads to Open book. Downloads leads to Inspect details. This is a tree, so shared children and cycles are intentionally not interpreted as another shape of graph.

## Quoted UTF-8 labels

```mermaid
flowchart TD
  A["Книги"] --> B["Проза"]
  A --> C["Наука"]
```

All labels retain their measured centering in Serif, Sans and Mono, in both light and dark themes.

## Readable fallback

This unsupported cycle remains visible as source rather than becoming an incomplete diagram.

```mermaid
flowchart LR
  A --> B --> A
```

Shift+F4 switches between reading and the original Markdown source.
