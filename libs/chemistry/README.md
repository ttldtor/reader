# Native chemistry

`reader_chemistry` is an optional C++23 static component for bounded chemical
composition and regular carbon-ring drawings. It uses `reader_math` for measured
upright element labels and index placement, and `portals::drawing` for owning
scenes. It performs no filesystem, network or process operations and needs no
JavaScript, TeX, TikZ or external renderer.

## Accepted subset

`validateChemicalFormula` and `prepareChemicalFormula` accept the **body** of a
`\ce{...}` command: `H2O`, `SO4^2-`, `SO_{4}^{2-}`, `Na^+`. Element symbols are
checked against the 118 named elements. Counts are positive decimal integers
without leading zeroes; terminal charges have an optional positive magnitude
followed by `+` or `-`. Only outer whitespace is allowed. Groups, isotopes,
reactions and nested commands are not implemented. This is a declared subset of
mhchem notation, not an implementation of the mhchem package.

`parseStructure` produces an owned six-vertex ring graph from the declared
Chemfig subset. `*6(-=-=-=)` draws alternating inset double bonds;
`**6(------)` draws an aromatic circle. A bare ring permits six single/double
edges; aromatic notation requires single edges. Whitespace between tokens is
allowed. The vertices are implicit carbon atoms. Branches, labels, fused rings,
stereochemistry and other ring sizes are unsupported. The aromatic circle is a
conventional representation of delocalization, not a drawing of individual
orbitals. No structure is inferred from a molecular composition such as C6H6.

## Admission and ownership

Input is bounded to 4096 original bytes and 128 element groups/vertices, including
an optional terminal charge as one group. Translation reserves a separate
bounded buffer before allocation; inserted index delimiters do not consume the
caller's original-byte allowance. Mathematical layout has a proportional,
bounded syntax-node allowance. All transient heap allocations and retained
scenes are admitted to the supplied source-budget root. Completed scenes retain
copied text, fonts and storage credits, not borrowed source text.

Unsupported notation is reported as an error so a caller can preserve the
original source. Capacity rejection and cancellation remain typed and retryable
where appropriate. Preparation never publishes a partial scene. Ring bond length
follows the configured font height; an insufficient viewport returns LIMIT
instead of changing topology or clipping. Colors and fonts come from the caller;
no page background is hard-coded into a graphic.

## Focused checks

Build `reader_chemistry_component_tests` with `READER_BUILD_TESTS=ON` and run
`ctest --test-dir BUILD -R '^reader\.chemistry_component$' --output-on-failure`.
The checks cover parser boundaries, explicit-script pixel oracles, three
independent interior strokes versus one aromatic circle, source/font lifetime,
resource admission and release, pre-cancellation and nonfinite geometry. The
presentation matrix uses three bundled regular faces, two palettes, three font
sizes and two widths. These checks do not certify chemical validity of a
reaction, full mhchem/Chemfig compatibility or physical terminal rendering.
