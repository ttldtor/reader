# Polyhydroxy examples

Each OH group attaches to an implicit carbon vertex. The bond connects to
oxygen; a left-facing label reads HO to keep oxygen next to the ring.

## Adjacent groups: catechol

```chemfig
*6(-(-OH)=(-OH)-=-=)
```

## Separated groups: resorcinol

```chemfig
*6(-(-OH)=-(-OH)=-=)
```

## Opposite groups: hydroquinone

```chemfig
*6(-(-OH)=-=(-OH)-=)
```

## Three groups

```chemfig
*6(-(-OH)=-(-OH)=-(-OH)=)
```

## Six groups and aromatic circle

```chemfig
**6(-(-OH)-(-OH)-(-OH)-(-OH)-(-OH)-(-OH))
```

The alternating-double-bond and aromatic-circle drawings are supported. Each
vertex can have at most one OH branch; other substituents, nested branches and
multiple branches on the same vertex remain visible as source.

```chemfig
*6((-OH)-=-=-=(-OH))
```

Shift+F4 switches between reading and the original Markdown. Dense structures
first shorten external OH bonds in a narrow viewport while
keeping measured labels and the ring unchanged. Physically impossible layouts
remain readable source without clipping.

End of polyhydroxy examples.
