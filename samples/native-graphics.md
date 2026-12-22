# Native Markdown graphics

The formula uses measured font glyphs, including a raised exponent.

```math
E=mc^2
```

The same drawing component renders a chain. In a narrow reading column, it stacks the blocks vertically.

```diagram
Input -> Process -> Output
```

## Readable fallback

Unsupported notation stays readable as source, without a failed or empty image.

```math
\unknown{value}
```

Use Shift+F4 to switch between reading and the original Markdown source.
