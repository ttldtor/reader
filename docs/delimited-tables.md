# CSV and TSV tables

Open a `.csv` or `.tsv` file in Reader or select it in **Open book**. CSV uses
commas and TSV uses tabs. Quoted cells may contain delimiters, doubled quotes and
authored CR/LF line breaks. Formulas remain literal text and are never executed.
Semicolon dialect guessing is not provided.

Use **Shift+F4** or **Menu → View as text** for the
ordinary literal text viewer. It preserves authored separators, quotes and
physical line breaks, including files with malformed table quoting. It uses the
same bounded source viewer as large text files, even for small CSV/TSV inputs;
the complete file is never materialized. Text search and normal text navigation
are available there. **View as table** returns to the parsed record window.
The requested encoding survives view changes and encoding selection preserves
the active view. Switching reopens the source: the table starts at its first
window and text uses its separately saved byte position, when state is enabled.
A new explicit file open defaults to the table. The view selection itself is
session-local and does not change how other text files open.

The table displays a finite window of complete source records. **PgUp/PgDn**
move through the file; **Menu → Previous page / Next page** provides the same
navigation by mouse. A displayed record number is the
original one-based record ordinal, including quoted multiline records. It is not
an index into the window or a physical source line number.

Use Up/Down to select a record and Left/Right to select a column. The **Columns**
pager appears only when the current window needs several column pages; its
**< / >** buttons include access to columns after 64. The last page has only real
source columns. The detail strip identifies the selected record and column.
Its **< / >** buttons appear for long values; these and `[` / `]` expose consecutive
parts of the complete original cell. Progress indicates how much of the value
has been reached. Table previews never replace
the stored value. Embedded CR/LF/TAB appear as `\r`, `\n` and `\t`; terminal
controls are sanitized for display. **Retry / Cancel** appear during loading or
recovery; an idle table has no permanent duplicate navigation toolbar.

**Shift+F4** switches table/text in all three keymap profiles. It is the
`delimited-view` command in the configurable `global` context. For example,
`<bind command="delimited-view" context="global" keys="Alt+T"/>` replaces the
default gesture. Ordinary books keep F4 for Contents; their view toggle is hidden.

The total remains **unknown total** until sequential decoding and parser finish
prove EOF. An initial window does not validate the rest of the file. A later
malformed record or encoding error is reported while the previously accepted
window remains readable. **Retry** retries the current target; **Cancel** cancels
worker loading. An already accepted model transaction completes before another
navigation transaction is admitted. End does not scan an arbitrary large prefix
or claim an instant jump to an unknown last record.
Once the total is proven, End requests the actual last record; a distant restart
may still require bounded, cancellable replay.

## Encoding and storage bounds

**Text encoding** (`Alt+E` in the standard keymap) reopens the table with an
explicit policy. The bounded backend supports UTF-8, UTF-16 LE/BE, UTF-32 LE/BE,
Windows-1251 and Windows-1252. AUTO recognizes a Unicode BOM and otherwise uses
strict UTF-8. It does not label a heuristic prefix as whole-file validation.
Other Reader codecs currently report an unsupported bounded encoding rather
than loading the entire table. Decoded U+0000, malformed scalar sequences and
conflicting BOMs are errors. Zero bytes inside valid UTF-16/32 scalars are valid.

The backend defaults are 64 records, 2 MiB of owned window capacity and 4096 cells
per window, enforced together. Parser limits are 64 KiB per field, 256 KiB per
record and 1024 columns, measured in decoded UTF-8 bytes. A record that cannot fit
an empty window fails explicitly. Values are not silently truncated to satisfy a
window or preview limit.

Each worker quantum admits at most 64 KiB of original source bytes. Record-aware
decoder checkpoints are bounded to 128 entries; older Prev targets may require
cancellable replay from an earlier retained checkpoint or the origin. Navigation
time depends on replay distance, while retained storage remains bounded. No
whole-file string, row array or physical-line index is created.

Window, parser, source-page and finite model owners retain separate shared-root
credit. Old and new windows remain charged simultaneously while either is pinned.
The UI reserves an 8 MiB presentation allowance before preparing bounded column
pages and previews, including owning grapheme storage and transactional old/new
frames on supported native standard libraries. These are admission allowances,
not process-RSS measurements or guarantees about arbitrary allocators.

## Integration

[`CsvFileReader`](../include/reader/csv_file.hpp) performs worker-only bounded
reads, strict scalar decoding and incremental parsing. A successful
`DocumentReadBatch::seal` precedes publication of rows or checkpoints.
[`CsvWindowModel`](../include/reader/csv_window_model.hpp) pins one immutable
window and reports only its actually admitted row count. Snapshot reads perform
no file I/O. Stable row identity is `{source record ordinal + 1, source epoch}`;
local window indices never stand in for global identity.

The existing Portals `VirtualTable` displays this finite snapshot. Reader owns
file/window navigation, column paging and full-cell details. A replacement model
is displayed only after the prepared-frame callback observes its exact revision.
Source replacement hides the old table until that receipt; an accepted queue
publication alone does not commit the displayed record range.
