# Roots and matrices

The native math component measures every glyph. The root bar clears the complete
radicand, including fractions and upper indices.

```math
\sqrt{1+x^2}
```

A fraction can contain a root, and a root can contain another root.

```math
\frac{1}{\sqrt{1+x^2}} + \sqrt{\frac{1}{1+\sqrt{x_2}}}
```

## A two-by-two matrix

Columns share their measured widths, and cells in each row share a baseline.

```math
A = \begin{bmatrix}1 & x_2 \\ \frac{1}{2} & \sqrt{y}\end{bmatrix}
```

Parentheses scale to the grid height. A tall fraction does not touch the next row.

```math
\begin{pmatrix}\frac{1}{1+x^2} & 0 \\ 0 & x^2\end{pmatrix}
```

A plain matrix has no outer delimiter.

```math
\begin{matrix}a & b \\ c & d\end{matrix}
```

## Readable fallback

This first subset requires nonempty rectangular cells. Empty cells, ragged rows,
indexed roots, other environments and formulas too wide for the viewport remain
readable source instead of becoming clipped or empty graphics.

```math
\begin{matrix}1 & 2 \\ 3\end{matrix}
```

Shift+F4 shows the original Markdown.
