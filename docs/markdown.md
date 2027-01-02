# Markdown reading

Reader keeps table cells, authored column alignment, nested quotation levels and
list continuation indents as document structure. Tables wrap text inside each
cell. A table following another block has a separating row; header labels use
the theme accent and bold text. Header dividers separate labels from values
without boxing every cell.

When a table has more columns than fit the current reading column, its header
shows `columns X-Y/N`. Use **Alt+Left** and **Alt+Right** while a table is visible
to move the column window. Resizing changes the number of visible columns;
searching for text in a hidden column brings that column into the window.
This window is temporary and does not change the source document.

The opening top-level title is centered; subheadings and headings inside containers
align with their body text. Headings have a separating row before and after them;
adjacent headings share the separator rather than stacking blank rows.

Quotes retain a gutter on continuation rows. Independent containers and quote
paragraphs have a separating row. A newly nested quote starts its guide on its
first content row, while the preceding gap keeps only already-open outer guides.
List markers appear on the first paragraph of an item; wrapped lines and later paragraphs keep the content inset.
Loose lists retain spacing; nested lists follow their own compact/loose policy.

Fenced code preserves authored spaces, tabs and blank lines. A soft continuation
has a separate `↪` gutter marker. This marker and quote/list gutters are display
decorations; search, links and saved positions keep canonical text coordinates.
The existing shared syntax highlighter remains responsible for code colors.

## Large inputs

Markdown is parsed into an owning document under the existing file, expanded
content, paragraph and structural limits. It is not a streaming parser for
arbitrarily large files. The viewport reads only bounded fragments of visible
cells and retains independent continuation state instead of constructing all
screen rows or repeatedly reading a long cell from its beginning. Source,
scanner and frame memory use the shared budget; admission failures keep their
typed cause. No limits are raised by enabling structured tables.

## Verification

A table starts at a block boundary. Its header and delimiter must have
the same number of cells. Other text stays in the paragraph, including
extra fields in a mismatched header. Short table rows are padded. Text on
the next nonblank line of a footnote continues the note unless a new
block or definition starts. Use four spaces for an additional paragraph.

`reader.markdown` checks parser structure, canonical cell ranges and limits.
`reader.markdown_compatibility` compares 652 [CommonMark 0.31.2](https://spec.commonmark.org/0.31.2/)
examples with the Reader model from revision `19c330b`. This offline suite
also checks tables inside containers, multilingual footnotes and task lists.
The snapshots cover text runs, styles, links, images, list markers, headings,
spacing, anchors and contents. They check Reader compatibility, including its
literal HTML policy. They do not measure HTML conformance. See the attribution
and adaptation notes in [the test data](../tests/fixtures/commonmark_0_31_2.inc).
Review any expected changes individually before updating these snapshots.
`reader.portals_document` checks the native adapter's metadata and source ranges.
`python tests/markdown_layout_smoke.py --help` describes the focused transport
checks for narrow/wide windows, light/dark themes, two-page reading, overflowing
columns and deterministic large inputs. Captured VT/color frames do not establish
physical terminal pixel fidelity.


## Reading and source views

Use **View source** in the menu or **Shift+F4** to inspect Markdown markup.
Use **Read Markdown** or the same shortcut to return to reading. Source view
reads the original file in bounded windows and uses shared syntax profiles for
Markdown and supported fenced code languages. Unsupported fence languages
remain plain text.

Switching from reading reveals the first authored source text in the current
paragraph. Moving in source view and switching back selects the nearest preceding
authored paragraph; markup has no one-to-one displayed character equivalent.
An unchanged round trip preserves the original exact reading mark.

Every document heading includes its filename and extension. **Document info**
shows the title, filename, and full absolute path. Focus the path field and use
Left/Right to inspect long paths. **Copy path** uses the native clipboard on
Windows; other platforms report an unavailable clipboard explicitly.

HEX viewing is planned separately.

Embedded language colors currently apply to top-level fenced blocks with up to
three leading spaces. Fences nested in lists or quotations retain Markdown's code
presentation; their inner-language coloring is not composed yet. This Source
limitation does not change nested lists and quotations in Reading view.

## Optional native graphics (experimental)

Build with `READER_ENABLE_NATIVE_MATH=ON` and/or
`READER_ENABLE_NATIVE_DIAGRAMS=ON` to render the first supported graphic blocks.
Both source-build options default to OFF; portable release packages enable both. The graphics use C++ libraries, an embedded trusted
Noto Serif font and the existing SIXEL transport; no JavaScript or external
rendering process is used. See the [build guide](developers.md#optional-native-markdown-graphics).

Generated formulas, diagrams and plots leave their exact background color
transparent, revealing the page's original text-cell background. This avoids
SIXEL's integer-percent rounding on the page surface. Theme colors are unchanged;
ordinary book illustrations remain opaque. Old graphics are cleared before
replacement, scrolling or resize.


A `math` fence accepts a bounded formula grammar with ASCII atoms and these constructs:

| Construct | Example |
| --- | --- |
| Upper and lower indices | `x^2`, `I_1`, `x_1^2`, `x^{n+1}_{12}` |
| Grouped or nested expressions | `{ab}_{12}`, `a^{b^2}` |
| Fractions, including nested fractions | `\frac{1}{2}`, `\frac{1}{1+\frac{1}{x^2}}` |
| Square roots | `\sqrt{1+x^2}`, `\sqrt{\frac{1}{2}}` |
| Matrices | `\begin{pmatrix}1 & 2 \\ 3 & 4\end{pmatrix}` |
| Left and four-corner indices | `\prescript{a}{b}{X}_c^d`, `\prescript{}{b}{X}` |
| Integral with side limits | `\int_{-\infty}^{\infty}\frac{1}{1+x^2}\,dx=\pi` |
| Explicit thin space | `\,` |
| Named symbols | `\pi`, `\infty` |

The braces around both fraction arguments are required. Whitespace is ignored;
indices without braces consume one atom. Both indices share the same horizontal
position, in either source order. Except for optional left index arguments,
empty groups and duplicate upper/lower indices are invalid. Input remains bounded to 4096 bytes, 128 syntax nodes (including
rows and script containers), and nesting depth 32; output must fit the viewport.
Binary operators (`+`, `-`, `*`) and relations (`=`, `<`, `>`) receive automatic
spacing; unary signs remain close to their operand. Indices use measured glyph
height and keep a minimum separation between upper and lower contents.

`\prescript{upper-left}{lower-left}{base}` attaches left indices. Append `_c^d`
for lower-right and upper-right indices. Either left argument may be empty;
the base is required and nonempty. With both left arguments empty, the result
matches the base exactly. Other empty groups remain invalid. Right indices
keep their existing order-independent layout and duplicate checks. For the same
base, left/right upper indices share one baseline, and left/right lower indices
share another. Letter tops can still differ because glyph heights differ.
Single-atom groups around the base preserve this alignment.

See [Four corner indices](../samples/math-prescripts.md) for labeled corners,
carbon-14 and omitted-left-index examples. The spelling follows the `mathtools`
[manual, section 4.2](https://tug.ctan.org/macros/latex/contrib/mathtools/mathtools.pdf#page=33);
Reader implements this bounded subset directly in C++ and does not load LaTeX.

`\int` uses upper/lower side limits, in either source order; either or both may
be omitted. Limits follow the ends of the taller integral sign. `\,` adds a thin
space, for example before `dx`. Plain input whitespace still has no width.
The [integral sample](../samples/math-integrals.md) shows the integral over the
real line equal to pi, its positive half and a finite interval.

Integral and infinity signs use bounded native vector contours because the
pinned serif face lacks those glyphs. Letters, digits and pi use font metrics.
The existing scene-command capacity is unchanged; complex expressions that
exceed it keep readable-source fallback. Explicit `\limits`, double/triple
integrals and aligned derivations are not supported in this slice.
This is not a full LaTeX implementation.

[Fractions and indices](../samples/math-fractions.md) is a complete Markdown example.

A `mermaid` fence accepts rectangular rooted trees and linear chains with ASCII
IDs and `-->` links. Start with `flowchart LR` (or `graph LR`); `TB`/`TD`
requests top-to-bottom layout. Labels can be ASCII text in square brackets or
quoted UTF-8 text. An ID can be reused to connect existing nodes; conflicting
labels are invalid. For example:

```mermaid
flowchart LR
    A[Book] --> B[Text]
    A --> C[Images]
```

The native C++ parser follows this subset of the
[Mermaid flowchart syntax](https://mermaid.js.org/syntax/flowchart.html);
it does not run Mermaid JavaScript. Trees have one root and one parent per
non-root node. Cycles, shared children, disconnected components, other node
shapes, edge labels, styles, directives and other diagram types remain readable
source. LR layouts adapt vertically when width is limited; trees can use a
compact indented layout rather than dropping branches. If the measured content
still cannot fit, the source remains visible. Labels remain single-line.

Square roots require a nonempty braced argument. Matrices use `matrix` (no
outer delimiter), `pmatrix` (parentheses) or `bmatrix` (square brackets).
Separate columns with `&` and rows with `\\`; all rows must have the same
number of nonempty cells. Cells can contain supported formulas, including
fractions, indices and square roots. Malformed or oversized expressions retain
their source. Indexed roots, aligned derivations and full LaTeX
remain outside this subset.

See [roots and matrices](../samples/roots-matrices.md) and
[branching trees](../samples/mermaid-trees.md) for complete examples.

[The native graphics sample](../samples/native-graphics.md) contains both blocks.
Their geometry uses the negotiated terminal cell dimensions and current reading
column; theme changes create a new presentation revision. Unsupported notation,
oversized input or a layout that cannot fit remains readable code text. Temporary
memory admission failure never silently changes the block kind in that revision.

The original file remains unchanged. Shift+F4 reveals its source with the normal
Markdown highlighting. Search and saved positions retain canonical block/text
coordinates; glyph-level selection and highlighting inside the generated raster
are not provided in this first slice.


Tables and Markdown images share one blank terminal row with adjacent text.
The separator belongs to the block boundary; rows of the same table remain
contiguous. Heading spacing is shared rather than added twice. This changes
presentation geometry only and does not insert synthetic source paragraphs.


Web and relative Markdown links retain their addresses and use the theme accent
with underlining. Choose **Link addresses** in the menu to inspect the first link in or after the current
paragraph, then use Up/Down or Previous/Next to browse the document index.
The address field is read-only; Left/Right scrolls long values and Escape closes
the dialog. Relative paths are relative to the document folder. Internal anchor
activation remains available through the existing link navigation. External
opening is not part of this version. The inspector shows addresses up to 128 KiB;
larger values remain in the original source, available with Shift+F4.

## Optional sampled plots (experimental)

`READER_ENABLE_NATIVE_PLOTS=ON` enables a separate native C++ extension, OFF
by default in source builds. The `plot` fence is a Reader-specific bounded
expression language, not a standard Markdown feature:

```plot
y=sin(x)+cos(x)/2
x=-6,6
```

Expressions support `x`, finite decimal/scientific numbers, constants `pi` and
`e`, parentheses, `+ - * / ^`, and `sin`, `cos`, `tan`, `sqrt`, `abs`, `exp`,
`log` (natural logarithm). Angles are radians. Exponentiation associates right;
`-x^2` means `-(x^2)`. Multiplication must be explicit. There are no variables,
assignments, scripts, arbitrary calls or JavaScript. The optional increasing
x interval defaults to [-6,6], bounded by [-1000,1000].

The expression component owns at most 128 nodes, accepts at most 512 input
bytes and limits parser depth to 24. Plots retain the existing 513-sample cap.
Undefined or overflowing samples are omitted. Conservative interval checks
break both lines and fill at potential poles or undefined regions, including
between samples. Some safe intervals can also be omitted when continuity
cannot be established conservatively. This is sampled visualization, not a
proof of continuity, integration or faithful capture of arbitrarily rapid
oscillation. An entirely undefined domain or a sampling for which no continuous segment can
be established stays readable source instead of displaying empty axes.

The y axis scales to finite sampled values and zero. Very large values may
compress nearby detail. General-expression area captions approximate only the
connected finite sampled pieces; with domain gaps they do not claim an integral
across singularities. The reciprocal-quadratic example retains its exact
finite-area annotation and distinguishes it from the full-real-line value pi.

With math enabled too, `reader_plot_math` draws titles through the existing
math renderer, including stacked fractions and indices. Square root and
absolute value titles currently use function notation `sqrt(...)` and `abs(...)`.
The generic sampled-data component remains independent of math. Theme colors,
source switching and existing native-block fallback/retry behavior are retained.

Runnable examples: [integral and area](../samples/integral-area.md),
[sine](../samples/sine-plot.md), and [expressions and domain gaps](../samples/plot-expressions.md).

The [graphic font settings](graphic-fonts.md) independently select trusted bundled
faces for mathematical blocks/titles and ordinary diagram/plot labels.

For the component matrix, mixed fixture and transport commands, see
[native graphics qualification](native-graphics-testing.md).


Optional chemical formulae and benzene rings are described in the [chemistry guide](chemistry.md).
