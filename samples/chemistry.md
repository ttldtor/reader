# Native chemistry

Four first examples use native C++ drawing, without JavaScript or a TeX installation.

## Water

The digit belongs below the baseline; element symbols stay upright.

```math
\ce{H2O}
```

## Sulfate ion

The oxygen count and the charge have separate positions: four below, two minus above.

```math
\ce{SO4^2-}
```

## Benzene: alternating double bonds

The six carbon vertices form one ring. Three inset parallel strokes mark double bonds.

```chemfig
*6(-=-=-=)
```

## Benzene: aromatic circle

The circle is an aromatic representation of the same ring, not an extra bond or atom.

```chemfig
**6(------)
```

## Readable fallback

Duplicate branches on the same vertex are unsupported and remain source.
Several OH groups on distinct vertices are shown in [the polyhydroxy example](polyhydroxy.md).

```chemfig
*6((-OH)-=-=-=(-OH))
```

Shift+F4 shows the original Markdown. Disabling native chemistry keeps all these blocks as source.
