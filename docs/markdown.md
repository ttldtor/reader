# Markdown reading

Reader keeps table cells, authored column alignment, nested quotation levels and
list continuation indents as document structure. Tables wrap text inside each
cell. Header dividers separate labels from values without boxing every cell.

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

`reader.markdown` checks parser structure, canonical cell ranges and limits.
`reader.portals_document` checks the native adapter's metadata and source ranges.
`python tests/markdown_layout_smoke.py --help` describes the focused transport
checks for narrow/wide windows, light/dark themes, two-page reading, overflowing
columns and deterministic large inputs. Captured VT/color frames do not establish
physical terminal pixel fidelity.
