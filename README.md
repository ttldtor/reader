# Reader

[Русский](README.ru.md)

Reader is a native C++23 terminal e-book reader for Windows Terminal, running on Windows or Linux in WSL2. It opens local TXT/TEXT, Markdown, HTML/XHTML, CHM, DOC, DOCX, ODT, RTF, FB2, FB2.ZIP, EPUB and unencrypted MOBI/AZW/AZW3 books, unencrypted PDF and DjVu pages, CBZ/CBR/CB7 comics and image folders, lays out UTF-8 text, and displays raster illustrations through SIXEL. Portals supplies the application lifecycle, input, focus, menus, frames, mixed-document layout, image viewport and native SIXEL output.

MOBI6 and KF8 use the independent native C++23 [MOBI core](libs/mobi/README.md). The core can be built and consumed without Reader; it does not use an external converter.

The reflowable text layout is monospaced. It preserves paragraph boundaries, headings, emphasis, supported alignment, the book's table of contents and internal note links. It does not implement a browser CSS engine or DRM removal. See [format support and limits](docs/formats.md).

## Build

Install a coherent Portals SDK with SIXEL, mixed-document paragraphs, local block navigation context and the image viewport before configuring Reader. `Portals_DIR` selects the directory containing `PortalsConfig.cmake`; the path below is an example. Configuration rejects an older SDK missing these APIs. Source development is explicit: `-DREADER_PORTALS_PROVIDER=SOURCE -DREADER_PORTALS_SOURCE_DIR=/path/to/portals`. It does not replace installed-package qualification.


Use a Visual Studio Developer PowerShell with the C++ toolset, a CMake version that reads preset schema 6, and Ninja. The compiler must support C++23. This dependency configuration supports Windows x64 and Linux x64; other architectures are not supplied by the pinned PDFium package. CMake downloads pinned dependency archives and verifies their SHA-256 hashes; the first configure needs network access.

```powershell
cmake --preset windows-debug -DPortals_DIR="C:/SDK/Portals/lib/cmake/Portals"
cmake --build --preset windows-debug
ctest --preset windows-debug
```

For an optimized build, replace `windows-debug` with `windows-release`. The executable is `build/windows-debug/reader.exe` or `build/windows-release/reader.exe`. See the [developer guide](docs/developers.md) for checks, documentation and dependency handling.

## WSL2 build and run

Run these commands inside an Ubuntu WSL2 shell in Windows Terminal. The Linux toolchain needs GCC 13 or newer with C++23 library support, Ninja, Python 3 for CLI tests, and CMake 3.25 or newer. The first configure downloads pinned dependencies.

```sh
cd /mnt/c/w/Reader
cmake --preset linux-release -DPortals_DIR="$HOME/sdk/portals/lib/cmake/Portals"
cmake --build --preset linux-release -j 4
ctest --preset linux-release
./build/linux-release/reader ./samples/format-original.epub
```

`linux-debug` provides a separate Debug build. The output is a native Linux executable named `reader`. Use Linux paths in both the command line and the path field: for example, `/mnt/x/books/book.epub` for a mounted Windows `X:` drive. Only drives mounted in WSL are available; use `wslpath` to translate a Windows path. The terminal must forward SIXEL and VT query replies. Reading state is separate from the Windows build, under `$XDG_STATE_HOME/Reader/positions` when that variable is absolute, otherwise `$HOME/.local/state/Reader/positions`.

## Open a book

Run the interactive reader inside a SIXEL-capable Windows Terminal session:

```powershell
.\build\windows-debug\reader.exe .\samples\format-original.fb2
```

Reader queries the terminal's pixel cell size with `CSI 16 t` before entering its event loop. If the terminal does not return usable geometry, supply the actual cell width and height in pixels:

```powershell
.\build\windows-debug\reader.exe --cell-size 10x20 .\samples\format-original.epub
```

`10x20` is an example, not a universal terminal cell size. An inaccurate value misaligns text and images. A negotiated geometry change retires and reopens the native session while keeping the book and logical position. An explicit cell-size override remains your declaration: relaunch with updated dimensions after changing the font.

Use `--no-images` for text-only reading. Format inspection does not enter the interactive terminal UI:

```powershell
.\build\windows-debug\reader.exe --inspect .\samples\format-original.epub
.\build\windows-debug\reader.exe --help
```

## Options

| Option | Meaning |
| --- | --- |
| `BOOK` | Local text book, PDF, comic archive or image-folder path. Quote paths containing spaces. |
| `--inspect BOOK` | Load and report the book without starting the interactive UI. |
| `--syntax auto\|author\|off` | Author-first highlighting with heuristic fallback, source tokens only, or no syntax colors; default `auto`. |
| `--code-language ID` | Fallback language/family for code regions without an author hint. |
| `--list-code-languages` | List supported identifiers without opening a book or creating state. |
| `--cell-size WxH` | Explicit terminal cell width and height, each 1–256 pixels. |
| `--columns N` | Requested reading width, 10–200 terminal columns; default 90. |
| `--alignment left\|center\|right\|justify` | Default paragraph alignment; default `left`. |
| `--memory-mib N` | Shared SDK/document/image admission budget, 64–4096 MiB; default 512. Includes retained owners and decoder overlap; not a process RSS limit. |
| `--cache-mib N` | Paged-source RGB budget, 16–1024 MiB; default 128. Includes retained pixel owners, not total process memory. |
| `--page-mib N` | Encoded comic page limit, 1–128 MiB; default 32. |
| `--no-images` | Hide illustrations and complete PDF/comic page images; navigation remains available. |
| `--pdf-dpi N` | PDF source raster resolution, 36–300 DPI; default 144. Independent of view zoom. |
| `--djvu-subsample N` | DjVu source pixel reduction: `auto` or 1–16; default `auto`, which fits output to the decoded-pixel limit when possible (otherwise reports an error). Independent of view zoom. |
| `--state-dir DIR` | Store reading state in the selected directory. |
| `--no-state` | Disable positions and recent-book history. |
| `--help` | Show built-in help without a book or terminal session. |

Saved preferences are restored unless an explicit command-line option overrides them. Exit codes are `0` for successful reading, help or inspection, `2` for usage errors, `3` for book errors, and `4` for runtime failures.

## Read and navigate

The top row contains the current book path and a **Commands** button. `F2` or the button toggles the command catalog. At 100 or more columns and 18 or more rows, the catalog appears in a 35-column sidebar when enabled. In a smaller window it is hidden initially; toggling it replaces the reading pane with a full-width catalog. The catalog scrolls through all commands with arrow keys, the mouse wheel or page keys. The document frame has no fixed title; a separated status band shows progress and the current `reading` or `contents` mode. Command captions and shortcuts use aligned columns. The catalog and shortcuts expose the current book's capabilities: image fitting/zoom for fixed pages, search for text, links where the book has internal targets, and illustrations where present. Unavailable shortcuts are harmless. `Escape` dismisses a status notice while retaining the focused editor's normal cancellation behavior; reading navigation clears notices too. `Tab` moves focus between controls.

To open another book, press `Ctrl+O` to focus the path field, paste or type a path (quoted paths with Unicode characters are accepted), then press `Enter`. Leaving the field does not open it. If loading fails, the current book stays open.

| Key or input | Action |
| --- | --- |
| Arrow keys, mouse wheel | Scroll the focused document or command catalog. |
| `PageUp`, `PageDown` | Scroll the focused document or command catalog by a page. |
| `Home`, `End` | Go to the beginning or end of the document. |
| `F2` | Toggle the command catalog. |
| `F4` | Open or focus contents; alongside reading from 120 columns and 18 rows. |
| `F5` | Change paragraph alignment. |
| `F6`, `Shift+F6` | Select the next or previous internal link. |
| `Enter` | Follow the selected link or activate the focused control. |
| `Alt+Left` | Return from a contents or note jump. |
| `F7` | Toggle illustrations. |
| `F10` | Quit. |

On Windows, state is stored under `%LOCALAPPDATA%\Reader\positions`. A saved position belongs to the canonical book path and is restored only when file size and modification time still match. State includes a source-block position and reading preferences. `--no-state` avoids these reads and writes.

EPUB XHTML is parsed as XML, so empty tags retain their boundaries. Actual HTML uses the tolerant HTML path. See [XHTML input rules](docs/formats.md) for namespace, entity and validation limits.

At 120 or more columns and 18 or more rows, `F4` opens contents in the left
35-column sidebar while the book remains visible. The sidebar replaces the
command catalog. Arrow/page keys, `Home`/`End`, the mouse wheel and clicks browse
entries; `Enter` opens a section and returns focus to reading, keeping wide
contents visible. `F4` focuses the open contents again; `F2` switches to Commands.
In a smaller window contents use the reading area. Resizing preserves the
selected entry and reading/history position; `Escape` returns to reading.

## Code highlighting

Reader uses author language/token markup first, then heading and content
heuristics within code regions. An unambiguous book title supplies weak context
for short source fragments; recognizable console, REPL and diff structure takes
precedence over that context. Python transcripts distinguish input, prompts and
output. Unified diffs distinguish added/removed lines and headers. Ambiguous
input can use a family or remain plain.
Reader also recognizes a bounded publisher CSS subset for block whitespace and
monospace source hints. A monospace font alone does not identify code. In Ruby
books, complete balanced definitions spread across ordinary paragraphs can form
conservative code regions; unsupported fragments may remain plain.
The catalogue includes languages, formats and lexer modes; its size does not
promise accurate recognition of every fragment. Try the authored
`samples/format-syntax.epub` fixture:

```powershell
.\build\windows-release\reader.exe .\samples\format-syntax.epub
.\build\windows-release\reader.exe --code-language csharp .\samples\format-syntax.epub
.\build\windows-release\reader.exe --list-code-languages
```

Author language metadata takes precedence over `--code-language`. Syntax options apply to this run and are not stored with the reading position. Mode `author`
uses supported source token classes; `off` disables syntax token colors. Text,
indentation and navigation remain unchanged. An unusable optional MOBI `filepos`
link preserves its visible text instead of preventing the book from opening.
See [format details and inference bounds](docs/formats.md#code-presentation).

## PDF pages

PDF uses native PDFium to render fixed pages through the same SIXEL viewport as
comics. Text, fonts, diagrams and embedded images remain part of each rendered
page; they do not become the monospaced reflowable text model. The original
three-page `samples/format-original.pdf` demonstrates fonts, vector shapes and
authored bookmarks. Start with that sample or substitute a local, unencrypted PDF:

```powershell
.\build\windows-release\reader.exe --pdf-dpi 144 .\samples\format-original.pdf
```

```sh
./build/linux-release/reader --pdf-dpi 144 ./samples/format-original.pdf
```

`F8` switches fit-page/fit-width. Arrow keys and the wheel pan, page keys select
pages, and the existing zoom controls apply. `F4` shows usable authored PDF
bookmarks when present, otherwise a page list. Positions, fit/zoom/pan and Recent
books use the normal paged-reading state. `--inspect` reports format, page count,
title, authored contents count and raster DPI without rasterizing a page or
changing reading state.

`--pdf-dpi` sets the source raster resolution for this session; its range is
36–300 and its default is 144. View zoom scales those cached pixels rather than
rerendering at a new DPI. Higher DPI can improve detail at the cost of rendering
time and RGB memory. `--cache-mib` bounds retained source RGB owners, including
external pins; it is not a process-memory limit. Page metadata and geometry are
indexed at opening, while requested page pixels are rendered lazily on a worker.

`--no-images` hides the entire PDF page behind a placeholder; it does not extract
PDF text. `F7` can show the page again. PDF reflow, text search/selection, syntax
highlighting, active page links, password entry, JavaScript, XFA and DRM removal
are outside this implementation. Encrypted PDFs, including empty-password
protection, are rejected. Native parser scratch memory is separate from the RGB
budget, and cancellation cannot forcibly interrupt every native parser or OS call.
See [PDF limits](docs/formats.md#pdf-fixed-pages) and [runtime packaging](docs/developers.md#pdfium-runtime).

## Comics

```powershell
.\build\windows-release\reader.exe .\samples\comic-demo.cbz
.\build\windows-release\reader.exe .\samples\comic-demo.cb7
.\build\windows-release\reader.exe .\samples\comic-demo
```

CBZ/ZIP archives, CBR/RAR archives, CB7/7z archives and image folders open as fixed raster pages, sorted naturally (`01`, `02`, `10`). Reader indexes names and sizes first, then reads and decodes the requested page on a Portals worker. It keeps up to three ready pages within the configured RGB byte budget; it does not load the whole comic or prefetch adjacent pages. Opening/indexing is synchronous, so a very large directory can delay opening.

`PageUp`/`PageDown` select pages. `Up`/`Down` and the wheel pan a tall page, then change page at an edge. `Left`/`Right` pan a wide page, otherwise select pages. `F8` toggles fit-page/fit-width and resets zoom; `+`/`-` in the reading pane or `Ctrl+Up`/`Ctrl+Down` change zoom from 25% to 800%. `F4` opens the page list; `Enter` selects a page and `Alt+Left` returns. `Home`/`End` select the first/last page. Image zoom is bounded by image/viewport limits; excessive sizes report an error.

Saved comic state contains a stable page name, fit, zoom and pan. Restoration also checks a page-manifest fingerprint; renamed/replaced pages invalidate stale state. Version-1 text bookmarks remain readable. `--no-images` shows a placeholder while preserving navigation. The included sample images are original small fixtures. RAR4 solid archives, split volumes and encrypted archives are unsupported. RAR5 solid pages may need predecessor decoding. DjVu is decoded by Reader's native C++ implementation as a fixed-page raster source; it adds no Rust runtime or external converter. Single-page DJVU/PM44/BM44 files and bundled DJVM documents are supported, with authored outline entries or a page-list fallback. `--djvu-subsample` accepts `auto` or an integer from 1 to 16; the default `auto` chooses a reduction up to 16 that fits the decoded-pixel limit, and fails if no supported factor fits. Explicit 1 requests full source resolution and can exceed that limit. Inspection reports the selected setting. Indirect external-component documents, SecureDjVu and Smmr/BGjp/FGjp image codecs are unsupported. DjVu text is not reflowed or searchable. CB7/7z supports Copy, LZMA and LZMA2, including solid data and compressed headers; encryption, split volumes, PPMd, BZip2 and Deflate codecs are unsupported.

Archive signatures and package contents take precedence over filename extensions: a RAR named `.cbz` opens as CBR, a 7z named `.epub` opens as CB7, and an EPUB with images remains a book. See [detection and RAR limits](docs/formats.md#container-detection-and-rar-comics).

Comic scrolling enters the **bottom** of the previous page when moving up across
its top; explicit `PageUp`/`PageDown` still select pages at the top. Wheel and Up/Down
input received before the requested page has prepared geometry is discarded,
so queued input cannot race through loading pages. The comic wheel step defaults
to one terminal cell row; `--comic-wheel-lines N` selects 1–20 rows per notch
(for example `--comic-wheel-lines 3`). Text and contents retain their usual step.

## Further reading

- [Formats, contents, notes and resource limits](docs/formats.md)
- [Architecture and terminal output ownership](docs/architecture.md)
- [Developer guide](docs/developers.md)
- [Third-party notices and redistribution requirements](THIRD_PARTY_NOTICES.md)

The project targets Windows Terminal with a native Windows process or a native Linux process in WSL2. Termux and other terminal hosts have not been qualified. A successful headless test does not establish that a particular terminal renders SIXEL correctly; check text, images, scrolling, resize and terminal restoration in the terminal used for reading.

## Find text

Press **Ctrl+F**, type a query, then use **F3 / Shift+F3** or Previous/Next to move through matches. The selected text is highlighted across wrapped lines. **Enter** in the query field keeps the found position and closes search; **Escape** cancels and returns to the position where search opened. Reopening keeps the last query for this book. Opening another book clears it.

Search is literal and case-sensitive within each paragraph. It preserves whole graphemes but does not normalize Unicode, match across paragraph boundaries or search image-only books. Search runs in the background using Portals FindBar. It retains up to 4,096 matches and reports truncation rather than an exact total beyond that prefix. Source limits are 100,000 text paragraphs, 1 MiB raw bytes per paragraph and 32 MiB projected text per query; a limit failure is reported instead of a partial search presented as complete.

## License

Reader's original code is distributed under the [Boost Software License 1.0](LICENSE.txt), with short SPDX source notices. Adapted MOBI implementation portions retain their MIT terms and attribution; generated syntax data and dependencies retain their own notices. See [third-party notices](THIRD_PARTY_NOTICES.md) and [MOBI source provenance](libs/mobi/NOTICE.md).

## Plain text

Open `.txt` or `.text` with the normal Reader command. `--encoding auto` accepts a UTF-8/UTF-16 BOM or otherwise requires valid UTF-8. Old encodings must be selected explicitly with `--encoding windows-1251` or `windows-1252`; undefined bytes, malformed Unicode and NUL-containing binary input are rejected. Explicit `utf-8`, `utf-16le` and `utf-16be` are also available.

The default `--text-mode reflow` joins neighboring nonblank lines into paragraphs. Use `--text-mode literal` to keep source lines, empty lines, spaces and tabs. A final line terminator does not invent another empty line. Bookmarks are separate for each text decoding/paragraph policy, so changing mode does not restore an incompatible block number.

```powershell
& 'C:\w\Reader\build\windows-release\reader.exe' --encoding windows-1251 --text-mode literal 'X:\books\notes.txt'
```

These options apply to plain text opened during the session; existing e-book containers keep their own encoding rules. Text files have no inferred heading hierarchy or hyperlinks.

## Markdown

Open `.md` or `.markdown` directly, for example `reader samples/format-original.md`.
MD4C 0.6.0 parses headings, emphasis, inline/fenced/indented code, lists, task
markers, tables (readable row text) and footnotes into the same owning book model.
Fence language labels feed native syntax highlighting. Headings supply contents;
fragment links and footnote links use ordinary Reader navigation and Back.
`--encoding` also applies to Markdown; `--text-mode` applies only to TXT.
Markdown bookmarks have an encoding-specific profile.

Raster images must be relative files inside the canonical document directory.
Repeated references share encoded data. Remote images remain alternative text;
no network request occurs. Missing local files, malformed/escaping paths and
symlinks escaping that directory report errors. SVG/vector rendering and links to
other documents are outside this format. Raw HTML is displayed literally.
Heading fragment aliases use ASCII lowercase and preserve Unicode bytes; no full
GitHub slug compatibility is claimed. See [format limits](docs/formats.md).

## Local HTML and XHTML

Open `.html`, `.htm` or `.xhtml` directly, for example
`reader samples/format-original.xhtml`. HTML uses the tolerant Lexbor parser;
XHTML uses the existing namespace-aware XML path. Malformed XHTML reports an
error and is never retried as HTML. The existing menus, contents, notes, search,
positions, alignment, code highlighting and SIXEL path are shared with e-books.

`--encoding` also controls standalone HTML (BOM or strict UTF-8 by default;
`--encoding windows-1251` for an explicitly selected legacy file). HTML meta
charset declarations are not used for encoding detection. XHTML keeps its XML
encoding declarations/BOM rules; `--encoding` does not override them. HTML
bookmarks have an encoding-specific profile.

Relative raster and linked CSS files must stay inside the canonical document
directory. Only the existing bounded whitespace/monospace/code CSS subset is
interpreted. Scripts, fonts, CSS imports, remote resources and browser layout are
not executed or fetched. Images use the existing lazy raster decoder; vectors
remain alternatives. Only `#fragment` links in this document are interactive;
links to other files or web pages remain visible and inactive. A `<base>` element
does not change the resource root. Text, CSS and encoded images share the
expanded-content budget. Resource errors remain explicit.

## Compiled HTML Help (`.chm`)

Reader opens local ITSF v2/v3 compiled HTML Help books. It reads section 0 and decompresses the LZX-compressed section 1, then extracts the default topic, topics referenced by the authored contents, and remaining HTML topics in that order. An authored `.hhc` table of contents keeps its hierarchy; headings provide a fallback. Text, supported local raster images and the existing bounded CSS/code subset use Reader’s normal reflowable model, including internal navigation, search, positions and recent books.

HTML decoding accepts UTF-8, a BOM-marked UTF-16 stream and Windows-1251/1252. Unsupported code pages are rejected explicitly. Scripts, ActiveX, remote resources and external converters are not used. Binary navigation features outside the supported HTML contents are not rendered; readable headings provide fallback. Reader does not reproduce browser or Windows Help page layout. Try `samples/format-original.chm`.

## Word 97–2003 `.doc`

Reader opens supported unencrypted Word 97–2003 binary documents directly. It reads text, paragraph/character formatting, styles and heading contents, internal links, notes, inline PNG/JPEG pictures and readable table text. Text-box stories follow logical order; original floating placement is not reproduced.

This is reflowed text, not Word page/font layout. Older dialects, encrypted/obfuscated documents, macros, OLE, active fields and external resources are unsupported. Unsupported vector/TIFF/floating drawings use caption fallback. Reader uses its native C++ parser without an Office converter. See [format limits](docs/formats.md#word-97-2003-binary-documents-doc). Try `samples/format-original.doc`.

## DOCX

Open an unencrypted `.docx` directly. Reader discovers the main WordprocessingML
part from package relationships, preserves core title/author metadata, then reads its body with the existing native ZIP
and XML libraries. Word or .NET is not required. Transitional and Strict namespace
URIs are recognized; same-named elements from unrelated namespaces do not acquire
Word semantics. See [Microsoft's document structure](https://learn.microsoft.com/en-us/office/open-xml/word/structure-of-a-wordprocessingml-document).

The reading subset includes paragraphs/runs, bold/italic/underline, paragraph
alignment, bounded basic style inheritance, heading contents, bookmarks/internal
links, referenced footnotes/endnotes with return links, and embedded PNG/JPEG/GIF/
BMP illustrations. Lists and tables use readable terminal fallbacks. Authored code
styles preserve code whitespace; a monospace font alone does not turn prose into
a code block. Normal prose is reflowed, tabs become spaces and hard line breaks
become ordinary paragraph boundaries.

This is reflowed reading rather than Word pagination. Fonts, exact list numbering
formats, floating drawings, arbitrary fields, OLE/macros, external resources and
vector graphics are not reproduced or executed. Cached field results remain text;
deleted revisions and instruction text are omitted. Remote links stay inactive.
Unsupported raster/vector alternatives preserve available descriptions. Existing
syntax highlighting, SIXEL, search and reading positions use the normal Reader
model. Missing parts, invalid references, unsafe paths, CRC/encryption failures and
configured limits report errors. `--encoding` does not override package XML rules.

Developer sample tool: `python tools/generate_office_samples.py --help`.
`--output-dir` defaults to `samples`; `--format docx`, `odt`/`all` replaces the original
generated DOCX/ODT/RTF samples only. No Office/runtime converter or network is used. Exit codes:
0 success/help,1 input/write error,2 invalid arguments. Open
`samples/format-original.docx` to try images, code, contents and a footnote.

## ODT

Open unencrypted .odt packages directly, without LibreOffice or a converter.
The native reader preserves title/author metadata, paragraphs, basic character
styles and alignment, headings/contents, lists, readable table rows, bookmarks,
internal links, footnotes/endnotes and packaged raster pictures through SIXEL.
Authored Code/Source/Preformatted styles use the existing automatic highlighter.

This is reflowed reading, not page-perfect office layout. Explicit text:s
spaces use nonbreaking spaces in prose; authored code keeps literal spaces.
Ordinary tabs become spaces. OLE, scripts, external images, complex drawing
geometry, headers/footers and tracked-change layout are not rendered. Encrypted
packages fail explicitly. Try samples/format-original.odt.

## RTF

Open local .rtf files directly. The native parser reads paragraphs, basic
bold/italic/underline, alignment, heading contents, authored code styles,
internal bookmark links and footnotes, readable list/table fallbacks, and PNG/JPEG pictures through
SIXEL. It uses no Word, LibreOffice or external conversion process.

Unicode RTF escapes and surrogate pairs are supported. Windows-1251 and
Windows-1252 byte text are supported; another active code page fails explicitly
when non-ASCII byte text needs decoding. An unsupported list-marker glyph alone
uses a generic bullet; that exception never changes ordinary body decoding.
Unicode escapes and their skipped
fallback bytes do not require that legacy decoder. Font-table charset selection
matters; an unsupported charset is not silently treated as Windows-1252.

Reader reflows text rather than reproducing office pages. Complex fields, OLE,
scripts, page furniture and annotations do not execute or become body prose.
Vector/DIB picture alternatives and complex layout are outside this subset.
Try samples/format-original.rtf. The sample generator accepts --format rtf;
all now generates the original DOCX, ODT and RTF files.

RTF nesting is limited to 64 groups, including the root; deeper input fails with a limit error.

For API callers, Limits::maxRtfWorkEvents controls cumulative RTF control/group
visits separately from stored blocks (default 8,388,608). File, image, paragraph
and depth limits still apply independently.

RTF first-line and block indents adapt to the reading width. Paragraph spacing
is rounded to terminal rows; large spacing is capped at two blank rows per side
by default. Narrow terminals reduce excessive insets to keep text visible. This
preserves the structure of indented front matter without reproducing paper pages.

## Recent books

`F9` or **Recent books** in Commands opens up to 20 recently opened books, newest
first. Titles come from book metadata, with the file path alongside; the file
name is a fallback. Arrow/page keys select, `Enter` opens and restores the normal
per-book position, `F2` returns to Commands, and `Esc` returns without opening.
A missing file stays listed and reports a recoverable error; the current book
remains open. The full-width list also works in compact terminals.

History starts with successful interactive opens in this version; older bookmarks
are preserved but not scanned to reconstruct a timeline. `recent.xml` is stored
in the same state directory as positions. `--no-state` disables history reads and
writes and hides the Recent command; inspection/help never update history.
Concurrent Reader instances use last-writer-wins history, not a shared database.

Contents selection uses a full-row contrasting band and an ASCII cursor, including
when the reading pane has focus. Its frame/footer advertise `F2 commands`, which
returns to the command catalog without following the selected chapter/page.
