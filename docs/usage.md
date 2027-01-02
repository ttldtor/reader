<!-- Detailed usage guide; the GitHub landing page is ../README.md. -->

# Reader user guide

[Русский](usage.ru.md)

CSV/TSV files open as [bounded record tables](delimited-tables.md), with window
navigation, column pages and complete-cell details. Their data is never loaded
as a whole text document. The initial total remains unknown until proven EOF.
**Shift+F4** switches between the ordinary bounded literal viewer and the table.
**Menu → View as text / View as table** provides the same action by mouse.
Both views preserve the requested encoding. Column and full-cell pagers appear
only when needed; PgUp/PgDn navigate record windows.

Reader is a native C++23 terminal e-book reader for Windows Terminal, running on Windows or Linux in WSL2. It opens local TXT/TEXT, Markdown, HTML/XHTML, CHM, DOC, DOCX, ODT, RTF, FB2, FB2.ZIP, EPUB and unencrypted MOBI/AZW/AZW3 books, unencrypted PDF and DjVu pages, CBZ/CBR/CB7 comics and image folders, lays out UTF-8 text, and displays raster illustrations through SIXEL. Portals supplies the application lifecycle, input, focus, menus, frames, mixed-document layout, image viewport and native SIXEL output.

MOBI6 and KF8 use the independent native C++23 [MOBI core](../libs/mobi/README.md). The core can be built and consumed without Reader; it does not use an external converter.

The reflowable text layout is monospaced. It preserves paragraph boundaries, headings, emphasis, supported alignment, the book's table of contents and internal note links. It does not implement a browser CSS engine or DRM removal. See [format support and limits](formats.md).

## Build

Install a coherent Portals SDK 0.11.0 or newer with SIXEL, mixed-document paragraphs, local block navigation context and the image viewport before configuring Reader. `Portals_DIR` selects the directory containing `PortalsConfig.cmake`; the path below is an example. Configuration enforces this minimum SDK version and checks the required APIs. Source development is explicit: `-DREADER_PORTALS_PROVIDER=SOURCE -DREADER_PORTALS_SOURCE_DIR=/path/to/portals`. It does not replace installed-package qualification.


Use a Visual Studio Developer PowerShell with the C++ toolset, a CMake version that reads preset schema 6, and Ninja. The compiler must support C++23. This dependency configuration supports Windows x64 and Linux x64; other architectures are not supplied by the pinned PDFium package. CMake downloads pinned dependency archives and verifies their SHA-256 hashes; the first configure needs network access.

```powershell
cmake --preset windows-debug -DPortals_DIR="C:/SDK/Portals/lib/cmake/Portals"
cmake --build --preset windows-debug
ctest --preset windows-debug
```

For an optimized build, replace `windows-debug` with `windows-release`. The executable is `build/windows-debug/reader.exe` or `build/windows-release/reader.exe`. See the [developer guide](developers.md) for checks, documentation and dependency handling.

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
| `--theme auto\|light\|paper\|dark\|midnight` | Appearance for this session; default is the saved choice or `auto`. |
| `--memory-mib N` | Shared SDK/document/image admission budget, 64–4096 MiB; default 512. Includes retained owners and decoder overlap; not a process RSS limit. |
| `--cache-mib N` | Paged-source RGB budget, 16–1024 MiB; default 128. Includes retained pixel owners, not total process memory. |
| `--page-mib N` | Encoded comic page limit, 1–128 MiB; default 32. |
| `--no-images` | Hide illustrations and complete PDF/comic page images; navigation remains available. |
| `--pdf-engine MODE` | `pdfium` (default), `prefer-native` for compatibility fallback at open, or `native` to require the C++ engine. |
| `--pdf-dpi N` | PDF source raster resolution, 36–300 DPI; default 144. Independent of view zoom. |
| `--djvu-subsample N` | DjVu source pixel reduction: `auto` or 1–16; default `auto`, which fits output to the decoded-pixel limit when possible (otherwise reports an error). Independent of view zoom. |
| `--state-dir DIR` | Store positions, recent books and the global theme preference in the selected directory. |
| `--no-state` | Disable position, recent-book and theme-preference reads and writes. |
| `--keymap standard\|vim\|emacs` | Select a session profile without reading the implicit file. |
| `--keymap-file FILE` | Read an explicit keymap file; mutually exclusive with `--keymap`. |
| `--help` | Show built-in help without a book or terminal session. |

Saved preferences are restored unless an explicit command-line option overrides them. Exit codes are `0` for successful reading, help or inspection, `2` for usage errors, `3` for book errors, and `4` for runtime failures.

## Read and navigate

The top row shows the filename (including its extension) and book title when space permits. In narrow windows, a distinct book title takes priority alongside the extension; filename-derived titles keep the filename. It also provides one always-visible **Menu** button with its active key binding (`F2` by default). Reading starts with the menu closed at every window size. Click **Menu** or press `F2` to reach **Open book**, **Library**, **Settings** and the other available actions: a sidebar at 100+ columns and 18+ rows, otherwise a full-width surface. `F2` or Escape closes it. `Ctrl+O` opens the common file chooser, `F1` the library, `F4` the contents and `Ctrl+F` search. Actions remain capability-aware, preserve configured keymaps, and scroll with keys or the wheel. The separated status band keeps reading progress visible. `Tab`/`Shift+Tab` move focus between visible controls.

**Settings** is near the top of Menu. Appearance, Controls, Reading, Book typography, Source and Document tools are separate groups. Each value shares one row with its setting name. `Up`/`Down` move between available controls; `Home`/`End` reach the first/last available option, and `Tab`/`Shift+Tab` remain supported. `Left`/`Right` select the previous/next value; `Enter`, Space or a mouse click select the next value. **Theme** chooses Auto, Light, Paper, Dark or Midnight in the same form and saves immediately, like other preferences. Escape or the top-frame close control dismisses Settings; there is no separate bottom Close or Apply step. A resize restores the active option and its current value. Document tools retain their ordinary actions and nested-dialog input. See [grouped settings](settings-panel.md).

To open another book, press `Ctrl+O`. Enter a native path without shell quotes, or browse directories and select a file with Enter, double-click or **Open**. **Up** / `Alt+Up` goes to the parent; **Back** / `Alt+Left` restores recent navigation and selection. **Find** searches names across the whole folder; **First**, **Previous** and **Next** browse bounded pages. The chooser shows all files, including source files without an extension. Unicode paths are supported. Directory metadata is read in the background with bounded listing size; large folders remain reachable through pages rather than a truncated prefix. The selected file is opened only after the chooser closes. If loading fails, the current book stays open. Book navigation and Reader shortcuts are suspended inside the modal; `F10` still exits.

In **Menu → Settings → Reading → Pages**, choose **One** or **Two**. Text is laid out in reading columns; PDF, DjVu and image books show adjacent pages. If the window is too narrow, Reader temporarily shows one page and restores the selected two-page layout when space permits. The selection is saved when state is enabled.

Resizing the open file chooser preserves its directory, page, selection, filter, unfinished Path/Find text and focus. Directory metadata is read again after resizing.

| Key or input | Action |
| --- | --- |
| Arrow keys, mouse wheel | Scroll the focused document or command catalog. |
| `PageUp`, `PageDown` | Scroll the focused document or command catalog by a page. |
| `Home`, `End` | Go to the beginning or end of the document. |
| `F2` | Toggle the command catalog. |
| `F4` | Open or focus contents; alongside reading from 120 columns and 18 rows. |
| `Shift+F4` | Switch CSV/TSV between table and literal text. |
| `F5` | Change paragraph alignment. |
| `Shift+F5` | Cycle reading width: column/full window; source width: column/full window/no wrap. |
| `F6`, `Shift+F6` | Select the next or previous internal link. |
| `Enter` | Follow the selected link or activate the focused control. |
| `Alt+Left` | Return from a contents or note jump. |
| `F7` | Toggle illustrations. |
| `F10` | Quit. |
| `F12` | Cycle the appearance through `auto`, `light`, `paper`, `dark` and `midnight`. |

On Windows, state is stored under `%LOCALAPPDATA%\Reader\positions`. A saved position belongs to the canonical book path and is restored only when file size and modification time still match. State includes a source-block position and reading preferences. `--no-state` avoids these reads and writes.

## Keymaps

Open **Menu → Settings → Controls → Keymap** and select **Standard**, **Vim** or **Emacs**. The choice takes effect immediately and is saved separately in `keymap-selection.xml` when state is enabled. It does not modify an existing custom `keymap.xml`. On startup, an explicit `--keymap` or `--keymap-file` takes precedence, followed by the saved Settings choice, then the implicit `keymap.xml`, then Standard. A choice made in Settings replaces the active mapping for the current session even when the session started with a command-line override; the saved choice applies on later starts without that override. To use a custom mapping after choosing a Settings profile, pass `--keymap-file` explicitly. `--no-state` makes Settings changes session-only and skips implicit files; an explicit `--keymap-file` still works. Help and inspection neither load keymaps nor create state. F11 reloads the current selected source.

| Profile | Reading and list navigation | Other shortcuts |
| --- | --- | --- |
| Standard | Arrows, page keys, Home and End | Existing command shortcuts |
| Vim | `j`/`k`, `g,g`/`G`; `Ctrl+F`/`Ctrl+B` page | `/` find, `n`/`N` next/previous match |
| Emacs | `Ctrl+N`/`Ctrl+P`, `Ctrl+V`/`Alt+V`, `Alt+<`/`Alt+>` | `Ctrl+S` find, `Ctrl+R` previous match, `Ctrl+X,Ctrl+F` open, `Ctrl+X,Ctrl+C` quit |

These are navigation profiles, not full Vim or Emacs editing modes. List navigation applies to contents and other lists; text fields retain printable keys, navigation and paste. The command catalog shows the active shortcuts. Terminals may intercept or encode some shortcuts identically, so availability depends on the terminal.

For example, save this as `keymap.xml` in the state directory or pass its path with `--keymap-file`:

```xml
<keymap version="1" profile="vim" timeout-ms="1000">
  <bind command="down" context="reading" keys="j | Down"/>
  <unbind command="theme" context="global"/>
</keymap>
```

Command IDs: `commands` (`read` is an alias), `open`, `recent`, `contents`, `alignment`, `width-mode`, `images`, `theme`, `delimited-view`, `next-link`, `previous-link`, `follow`, `back`, `up`, `down`, `previous-page`, `next-page`, `scroll-page`, `beginning`, `ending`, `page-fit`, `zoom-in`, `zoom-out`, `quit`, `find`, `find-next`, `find-previous`, `reload-keymap`, `library`, `library-add`, `library-filter`, `library-rescan`, `library-cancel`, `library-sort`, `library-next`, `library-previous`, `opds`, `opds-local`, `opds-connect`, `opds-search`, `opds-home`, `opds-back`, `opds-next`, `opds-previous`, `opds-cancel`, `opds-retry`, `opds-new`, `opds-edit`, `opds-save`, `opds-remove`, `opds-open`, `book-details`, `book-card-back`, `book-card-open`, `library-folders`, `opds-close-editor`. Contexts are `global`, `reading` and `list`. `scroll-page` scrolls a viewport; page commands select the previous/next comic page.

A binding replaces all alternatives for that command and context. `|` separates alternatives and commas separate strokes, such as `g,g` or `Ctrl+X,Ctrl+F`. Use `Space` for a space; literal ASCII letters and punctuation are single strokes. `Tab`, `Shift+Tab` and `Escape` are reserved; `Ctrl+H`, `Ctrl+I`, `Ctrl+M` and `Ctrl+[` are rejected because terminals alias them; `Ctrl+J` remains available. Global bindings cannot use plain printable keys or editor navigation keys, so custom maps preserve editor input. `F10` is a fixed emergency quit and cannot be overridden.

Press `F11` to reload the same source. Invalid or unreadable configuration produces a notice and falls back to Standard as a whole; fix the file and reload. Unknown, duplicate, conflicting or prefix-overlapping bindings are errors. Files are limited to 64 KiB, 128 entries, 8 alternatives per binding and 4 strokes per sequence; timeout is 100–5000 ms. Escape cancels a pending prefix, and a mismatching stroke is consumed without an action. Timeout is checked on the next event; there is no delayed action or timer. Mouse input, UI focus, book replacement, resize and stop reset a pending prefix.

## Appearance

Choose **Auto**, **Light**, **Paper**, **Dark** or **Midnight** in **Menu → Settings → Appearance → Theme**. Paper is warm and light; Midnight is near-black. `F12` cycles Auto → Light → Paper → Dark → Midnight.

The theme is shared between books. `--theme` overrides the saved choice for the
current session; changing the theme with `F12` saves the new choice in
`preferences.xml` in the state directory. With `--no-state`, the choice applies
only to the current session. If the preference file is invalid or unreadable,
Reader reports a notice and uses `auto` unless `--theme` was supplied.

At the start of each native session, Reader asks the terminal for its default
text and background colors, with a bounded 100 ms color wait. In `auto`, it uses
the pair to choose a coordinated palette and adjusts the foreground when needed
for readable text and selection. If either color is unavailable, it uses the dark fallback.
The manual `light`, `paper`, `dark` and `midnight` modes ignore the observed colors; returning to
`auto` with `F12` uses the session's saved observation. Reader does not change
the terminal palette or continually poll for theme changes. Book images keep
their source colors.

The terminal and its font render text ligatures. Reader does not switch OpenType
features itself. In Windows Terminal, the profile's `font.features` settings can
enable or disable features such as `liga` and `calt`; the effect depends on the
font. See [Windows Terminal font features](https://learn.microsoft.com/en-us/windows/terminal/customize-settings/profile-appearance#font-features).

EPUB XHTML is parsed as XML, so empty tags retain their boundaries. Actual HTML uses the tolerant HTML path. See [XHTML input rules](formats.md) for namespace, entity and validation limits.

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
monospace source hints, including the named Courier and Courier New families.
These names are hints only; a monospace font alone does not identify code. In Ruby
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
See [format details and inference bounds](formats.md#code-presentation).

## PDF pages

The [experimental C++ engine](../libs/pdf/README.md) handles scans and some
mixed pages with text, embedded TrueType and CFF fonts, paths and local outlines in
this process. Standard font shapes are approximate. Try
`reader --pdf-engine native samples/format-original.pdf` to require this path.
In `native` mode, files above 32 MiB and up to 128 MiB use a page index.
Reader can open the book before it knows whether every page can be drawn.
An unsupported page will report an error. Reopen with `--pdf-engine pdfium`
for the widest compatibility.

Use `--pdf-engine prefer-native` for compatibility selection at open. It keeps
PDFium for files above 32 MiB, multiple cross-reference sections, page labels
and annotations. Errors during rendering, malformed input and resource failures
do not trigger a retry. The PDFium runtime is still required.

By default, Reader uses PDFium to render fixed pages through the same SIXEL viewport as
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

Wheel and arrow input received while a page raster is preparing is coalesced into a bounded pending pan and applied to the accepted current view. A pending burst crosses at most one page or two-page spread; backward crossing enters its bottom. Changing the book, layout, fit, zoom, window size, or opening Contents discards unapplied queued input. This preserves logical input, not a physical smooth-scrolling guarantee.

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
See [PDF limits](formats.md#pdf-fixed-pages) and [runtime packaging](developers.md#pdfium-runtime).

## Comics

```powershell
.\build\windows-release\reader.exe .\samples\comic-demo.cbz
.\build\windows-release\reader.exe .\samples\comic-demo.cb7
.\build\windows-release\reader.exe .\samples\comic-demo
```

CBZ/ZIP archives, CBR/RAR archives, CB7/7z archives and image folders open as fixed raster pages, sorted naturally (`01`, `02`, `10`). Reader indexes names and sizes first, then reads and decodes the requested page on a Portals worker. It keeps up to three ready pages within the configured RGB byte budget; it does not load the whole comic or prefetch adjacent pages. Opening/indexing is synchronous, so a very large directory can delay opening.

`PageUp`/`PageDown` select pages. `Up`/`Down` and the wheel pan a tall page, then change page at an edge. `Left`/`Right` pan a wide page, otherwise select pages. `F8` toggles fit-page/fit-width and resets zoom; `+`/`-` in the reading pane or `Ctrl+Up`/`Ctrl+Down` change zoom from 25% to 800%. `F4` opens the page list; `Enter` selects a page and `Alt+Left` returns. `Home`/`End` select the first/last page. Image zoom is bounded by image/viewport limits; excessive sizes report an error.

Saved comic state contains a stable page name, fit, zoom and pan. Restoration also checks a page-manifest fingerprint; renamed/replaced pages invalidate stale state. Version-1 text bookmarks remain readable. `--no-images` shows a placeholder while preserving navigation. The included sample images are original small fixtures. RAR4 solid archives, split volumes and encrypted archives are unsupported. RAR5 solid pages may need predecessor decoding. DjVu is decoded by Reader's native C++ implementation as a fixed-page raster source; it adds no Rust runtime or external converter. Single-page DJVU/PM44/BM44 files and bundled DJVM documents are supported, with authored outline entries or a page-list fallback. `--djvu-subsample` accepts `auto` or an integer from 1 to 16; the default `auto` chooses a reduction up to 16 that fits the decoded-pixel limit, and fails if no supported factor fits. Explicit 1 requests full source resolution and can exceed that limit. Inspection reports the selected setting. Indirect external-component documents, SecureDjVu and Smmr/BGjp/FGjp image codecs are unsupported. DjVu text is not reflowed or searchable. CB7/7z supports Copy, LZMA and LZMA2, including solid data and compressed headers; encryption, split volumes, PPMd, BZip2 and Deflate codecs are unsupported.

Archive signatures and package contents take precedence over filename extensions: a RAR named `.cbz` opens as CBR, a 7z named `.epub` opens as CB7, and an EPUB with images remains a book. See [detection and RAR limits](formats.md#container-detection-and-rar-comics).

Comic scrolling enters the **bottom** of the previous page when moving up across
its top; explicit `PageUp`/`PageDown` still select pages at the top. Wheel and Up/Down
input received before the requested page has prepared geometry is discarded,
so queued input cannot race through loading pages. The comic wheel step defaults
to one terminal cell row; `--comic-wheel-lines N` selects 1–20 rows per notch
(for example `--comic-wheel-lines 3`). Text and contents retain their usual step.

## Further reading

- [Formats, contents, notes and resource limits](formats.md)
- [Architecture and terminal output ownership](architecture.md)
- [Developer guide](developers.md)
- [Third-party notices and redistribution requirements](../THIRD_PARTY_NOTICES.md)

The project targets Windows Terminal with a native Windows process or a native Linux process in WSL2. Termux and other terminal hosts have not been qualified. A successful headless test does not establish that a particular terminal renders SIXEL correctly; check text, images, scrolling, resize and terminal restoration in the terminal used for reading.

## Find text

Press **Ctrl+F**, type a query, then use **F3 / Shift+F3** or Previous/Next to move through matches. The selected text is highlighted across wrapped lines. **Enter** in the query field keeps the found position and closes search; **Escape** cancels and returns to the position where search opened. Reopening keeps the last query for this book. Opening another book clears it.

Search is literal and case-sensitive within each paragraph. It preserves whole graphemes but does not normalize Unicode, match across paragraph boundaries or search image-only books. Search runs in the background using Portals FindBar. It retains up to 4,096 matches and reports truncation rather than an exact total beyond that prefix. Source limits are 100,000 text paragraphs, 1 MiB raw bytes per paragraph and 32 MiB projected text per query; a limit failure is reported instead of a partial search presented as complete.

## License

Reader's original code is distributed under the [Boost Software License 1.0](../LICENSE.txt), with short SPDX source notices. Adapted MOBI implementation portions retain their MIT terms and attribution; generated syntax data and dependencies retain their own notices. See [third-party notices](../THIRD_PARTY_NOTICES.md) and [MOBI source provenance](../libs/mobi/NOTICE.md).

## Plain text

Open `.txt` or `.text` with the normal Reader command. The default `--encoding auto` honors a Unicode BOM, validates UTF-8, and attempts detection for legacy text. Detection is heuristic and may need a manual correction. `--encoding strict` accepts a Unicode BOM or valid UTF-8 without statistical detection. `--list-encodings` lists explicit choices; malformed sequences, undefined bytes and binary NUL are rejected.

The default `--text-mode auto` preserves the decoded TXT source layout: logical lines, blank lines, leading/trailing spaces, repeated spaces and tabs. Long source lines wrap to the available viewport without removing their authored line boundaries. Plain text uses the normal reading colors. AUTO does not infer a literary genre or reconstruct paragraphs; encoding detection remains independent.

Use explicit `--text-mode reflow` to join adjacent nonblank lines into paragraphs, trimming their outer ASCII spaces. Explicit `--text-mode literal` uses the same source-preserving layout as AUTO. A final line terminator does not invent another empty line. These choices apply to each TXT opened during the session. Bookmarks use the effective decoding/layout policy, so AUTO and explicit literal share compatible positions. Older heuristic reflow positions remain separate.

```powershell
& '.\build\windows-release\reader.exe' --encoding windows-1251 --text-mode literal 'X:\books\notes.txt'
```

These options apply to plain text opened during the session; existing e-book containers keep their own encoding rules. Text files have no inferred heading hierarchy or hyperlinks.

If an interactive TXT, Markdown or HTML open cannot be decoded confidently,
Reader offers a scrollable encoding chooser. Alt+E or Text encoding in Commands
also lets you correct an already opened text. Use arrows, wheel or Enter; Cancel
keeps the current book. The status shows the effective codec and marks heuristic
results as detected. The choice applies to that opening only and uses its codec's
bookmark profile; the next book again uses the session's CLI policy.
Binary NUL input and errors inside other book containers do not offer this retry.
The file dialog's Drives button lists Windows drive letters. On POSIX, Root
offers `/`. Up at a Windows drive root returns to the drive list. Selecting
a drive does not test other drives or change the current book.

## FB2 and FB2.ZIP

Reader displays an embedded metadata cover before the main text. If the same resource
already appears in the main body, it is shown there once. Missing or external cover
references are ignored; Reader does not fetch cover images from the network.

Authored `<empty-line/>` elements retain their blank rows, including consecutive
separators and gaps before pictures. Ordinary XML formatting whitespace does not
create extra paragraphs. The same behavior applies inside FB2.ZIP.

Existing reading marks are migrated when the book opens successfully. Use `Home`
to return to the added cover when resuming at an existing text mark. Older Reader
builds do not understand the new FB2 marks; use a separate `--state-dir` when comparing
versions. `F7` still controls whether illustrations are visible.

## Markdown

Open `.md` or `.markdown` directly, for example `reader samples/format-original.md`.
Reader’s built-in Markdown parser handles headings, emphasis, inline/fenced/indented code, lists, task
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
GitHub slug compatibility is claimed. See [format limits](formats.md).

## Local HTML and XHTML

Open `.html`, `.htm` or `.xhtml` directly, for example
`reader samples/format-original.xhtml`. HTML uses the tolerant Lexbor parser;
XHTML uses the existing namespace-aware XML path. Malformed XHTML reports an
error and is never retried as HTML. The existing menus, contents, notes, search,
positions, alignment, code highlighting and SIXEL path are shared with e-books.

`--encoding` also controls standalone HTML (BOM, validated UTF-8 or detection by default;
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

This is reflowed text, not Word page/font layout. Older dialects, encrypted/obfuscated documents, macros, OLE, active fields and external resources are unsupported. Unsupported vector/TIFF/floating drawings use caption fallback. Reader uses its native C++ parser without an Office converter. See [format limits](formats.md#word-972003-binary-documents-doc). Try `samples/format-original.doc`.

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

## Local library

Only one process can scan a catalogue at a time; other sessions can still query it.
The empty `.scan.lock` sidecar is persistent: its presence alone does not mean
a scan is running. Existing custom keymaps that use the new F1 or Alt shortcuts
must explicitly unbind or remap the conflicting command.

Start with `reader --library` to open the catalogue without a book, or use
`reader --library-root "C:/Books"` to add and scan an explicit folder in the
background. The option can be repeated up to eight times and implies
`--library`; an optional book can still be supplied. In a normal reading session
F1 opens the library on demand and returns to the book. A normal start does not
open the catalogue database or scan folders. Help and `--inspect BOOK` do not
open the catalogue or scan the supplied library roots.

Choose **Folders**, then enter a folder in the Folder field or use **Browse** to choose it. Confirm with **Add folder**, Enter in the field or Alt+A; choosing or cancelling the browser alone does not add a root or start a scan. Search
live by title or author (Alt+F, or Ctrl+F in the standard keymap); use Up/Down
and Enter to open a result, Escape from the list or F1 to return. Tab and
Shift+Tab move focus. Alt+R rescans; Cancel scan requests cooperative
cancellation. Alt+S cycles title, author, format and recent insertion order;
Alt+P and Alt+N move through pages of 100 results. Searches can wait for an
ongoing scan to finish. Matching folds ASCII, Latin-1 and Cyrillic case, but
does not perform full Unicode normalization.

Publication lists show the title on its own line, followed by the author and format on a second line. Long titles and authors end with an ellipsis; format space is reserved. Both lines belong to the same selected publication: clicking either opens it, and a right-click shows its details. Page keys and the wheel move by publications. OPDS navigation folders and format choices remain single-line entries.

The catalogue is `library.sqlite` in the state directory. `--no-state` uses an
in-memory catalogue and does not persist catalogue, positions, recent books or
preferences; explicitly supplied folders are still read. FB2, FB2.ZIP, EPUB,
DOCX and ODT provide bounded metadata; other supported files use filename and
format fallback. Metadata is a hint, not proof of identity. Overlapping roots
are rejected and nested symlinks are not followed. An incomplete, failed or
cancelled scan does not mark unseen files missing. Missing entries remain and
a file returning to the same path restores its catalogue identity. A rename or
new path creates a new entry: positions and recent history remain path-based,
with no automatic migration or ISBN merge.

Default limits include 64 roots, 100,000 visited entries per scan and catalogue
entries, 64 directory levels and a 256 MiB main database (bounded WAL overhead
is separate). The local catalogue does not access the network unless you explicitly open OPDS.


## Book details

The card separates its action bar from the content with a thin themed rule and spacing. Bibliographic fields and the description have a blank interval; actions remain accessible while the description scrolls.

In the local library or an OPDS book list, select a publication and choose
Details (Alt+I by default), or right-click its row. The card shows the title,
authors, series, language, identifiers, available formats and description, with
an optional cover alongside the text. Local entries show their indexed format;
OPDS entries show supported direct acquisition formats. Different files or
editions are not merged by title or ISBN.

Up/Down, Page Up/Down and Space scroll the card; Tab/Shift+Tab move focus.
Escape, F1 or Back to list returns to the same catalogue without opening a book.
Open book opens a local copy. Choose format returns to the OPDS format list;
a card opened for an already selected format offers an explicitly named Open
or Download action according to the availability of its registered local copy. Viewing a card alone does not download the book or change its reading
position or recent-books history.

Descriptions and covers are read on demand, not during indexing, hover or paint.
Embedded details are supported for FB2, FB2.ZIP and EPUB; other formats show their
available bibliographic metadata. Local optional detail reads are bounded to
32 MiB, descriptions to 16 KiB and encoded covers to 4 MiB by default. A cover
beyond the scan limit of a large FB2 may be unavailable while metadata remains
readable. OPDS summary/content is shown as plain text; opening its card may fetch
the advertised cover over the existing verified HTTP(S) transport. `--no-images`
skips cover fetching and output. Covers remain transient in memory rather than
being written into the library. Missing, malformed or over-budget covers keep
the textual card available. Admission failure of the card itself returns to the
list with a diagnostic and preserves the current reading book.

### Downloaded books

Choose **Menu → Downloads**, or **Downloads** in the local library, to see registered OPDS acquisitions. Ordinary scanned books stay in **Local books**. The list works without contacting the provider, including after its saved catalogue bookmark is removed; copying a file into the download directory does not register an acquisition.

Search, Sort, Previous and Next use the existing bounded catalogue pages. Switching between Local books and Downloads resets the search and page; returning from a card or reading retains the current downloaded list. **Refresh** checks availability for the displayed page on the background worker, without scanning folders or downloading books.

Use **Open** or Enter to read the local copy, **Details** for the existing book card, and **Full path** to inspect its filename and absolute path without opening it. Full path is also available from the downloaded-book card. In compact terminals, **Local books**, **Full path** and the card's **Back to list** are shortened to **Library**, **Path** and **Back**. The read-only inspector scrolls with Left/Right and Home/End; **Copy path** copies the inspected selection, not the previously read book.

An unavailable copy stays marked **[missing]**; its indexed card and full path remain accessible. Open does not reacquire it. Restore the file and use Refresh to update availability. This surface has no deletion or automatic cleanup actions and never evicts downloads.

## OPDS catalogues

Press Alt+O to open your saved catalogue list. Choose New, enter a Name and
HTTP(S) URL, then Save (Enter in the URL field also saves). Saving works offline;
up to 32 named catalogues persist in the library database across restarts. Select
a row with the mouse or Up/Down, then press Enter or Open to connect.
New/Edit reveals the bookmark form; Escape or **Cancel edit** closes it.
Successful Save returns to the list; a validation error keeps the form available.
Closing a form does not undo a Save already accepted by the worker. Editing a field while Save runs keeps the newer draft open.
Edit changes its name or address;
Remove deletes only the bookmark, keeping downloaded books and their source data.
Your chosen name survives later connections. With `--no-state`, this list lasts
only for the current process. Connect opens the URL field directly; successful
connections also remember new URLs. `reader --opds URL` opens a feed directly.

Navigate entries with Up/Down and Enter; an entry with supported direct downloads
shows the available formats. A registered, available local copy is labelled
**Open FORMAT** in the list and card; other formats show **Download FORMAT**.
Enter opens the local copy without downloading it again, or downloads a missing
copy and opens it. Availability is refreshed when the format list is prepared;
activation checks again, so a file removed afterwards can be downloaded anew.
To search, press Alt+F or Ctrl+F in an open catalogue, type an author
or title in Search books and press Enter (or Find). Search uses the catalogue's
advertised OpenSearch or Atom link; unavailable page actions are hidden.
Previous and Next follow page links; Back returns to the previous page.
Catalogues returns to your saved list without a network request. Local books
returns to the local catalogue. Cancel requests cancellation of active work.

Within OPDS, Tab/Shift+Tab cycle through eligible catalogue controls, editors and
results. Arrow keys move between buttons; they continue to select rows in the
results and edit text inside fields. Escape returns from a control to the results;
F2 still opens the main menu. Disabled or hidden actions are skipped. Returning
with Back restores the selected parent entry. The most recent 16 parent pages
are retained; this does not limit forward catalogue depth.

A failed request leaves the last successful catalogue and selection available.
The message is grouped in a separate frame with theme-derived error emphasis.
The wrapped message distinguishes empty/declaration-only responses, malformed
XML and HTML pages. Retry explicitly repeats only the failed feed request;
it does not repeat a book download or a bookmark write. A cancelled request is
not retried automatically. HTTP/XML limits and TLS verification stay enabled.

Reader never contacts an OPDS server on ordinary startup or during folder scans.
Downloads go to the `downloads` folder in the state directory, unless
`--download-dir DIR` supplies another location. With `--no-state`, explicitly
supply `--download-dir` to download; the catalogue itself is temporary. Download
filenames are generated independently of the title; the library keeps provider
metadata alongside the local file. No ISBN/title-based automatic merge occurs.

This first implementation supports Atom OPDS 1.2 and OpenSearch, HTTP(S),
public feeds and supported direct acquisition links. OPDS 2.0, logins, purchases,
lending and DRM are not implemented. TLS certificate and hostname verification
stay enabled. Fetches, parsed feeds and downloads have finite limits; cancellation
is cooperative and some DNS/filesystem calls may delay it.


### Large TXT and source

Recognized source files of every size and TXT/text above 64 MiB open through
bounded byte windows. One/Two pages, navigation and literal Find reuse the native
viewer. Original newlines, blank lines and tabs are preserved; visual wrapping
never changes the file. Progress and bookmarks refer to original encoded file
bytes, with a separate position profile from eager book paragraphs.

Source syntax uses the shared Portals engine and catalogue, including D and F#.
The viewer shows immediate local PREVIEW colors and automatically qualifies
full-source context on a background worker using bounded RAM and quota-controlled
temporary disk storage. Navigation and resizing do not restart that source job.
EXACT is published only after the complete lexical pass and a source revision
seal. At a cold distant position PREVIEW can change as context becomes available;
opening or seeking does not wait for a whole-file scan. The status distinguishes
preview, refinement and exact roles. Closing/replacing the source cancels its job.
A memory/disk/codec/backend limit leaves a typed syntax limitation rather than
claiming exact colors. SQL uses PostgreSQL by default; a bounded leading
ASCII/UTF-8 MySQL dump header selects MySQL.

Use --list-code-languages for canonical names and --code-language ID to override
a filename hint. Ambiguous extensions such as .m, .st, .pb and .bas open as literal
source with plain colors until a language is selected. Existing .fs, .r and .pl
hints select F#, R and Perl respectively. Author language labels in book code
blocks take precedence over the override. --syntax off disables lexical colors;
--syntax author retains authored token roles only.

Source line gutters distinguish proven physical line numbers from unknown context
(?); + means a proven number exceeds the seven-digit gutter. Wrapped rows repeat
the same known physical line number.

Choose UTF-8/16/32 or Windows-1251/1252 explicitly when needed. Large-file AUTO is
provisional BOM/UTF-8 projection, including after End; it does not claim whole-file
validation or statistical legacy detection. Unsupported huge-file codecs and explicit
TXT `--text-mode reflow` report an error. Source remains literal. Container limits
are unchanged; large EPUB and Office streaming are not included.

The chooser shows all files, including recognized source names without an extension.


### Document information and Markdown source

**Menu → Document info** shows the title, filename, and absolute path for every
local document, including books, fixed pages, and comics. Focus the
filename or path field and use Left/Right or Home/End to inspect the complete
value. Both fields are read-only. **Copy path** copies the complete path on Windows; other platforms explicitly report an unavailable clipboard.

For Markdown, **Menu → View source / Read Markdown** or **Shift+F4** toggles the
reading presentation and bounded original text. Source mode highlights markup
and supported fenced code languages; `--syntax off` keeps it plain. The header
identifies **[Reading]** or **[Source]**. Moving between representations selects
the nearest authored paragraph; an unchanged round trip preserves the exact
reading mark. Source viewing supports Unicode and Windows-1251/1252; unsupported
source codecs leave the current reading view intact with an explicit error.

Embedded language colors currently apply to top-level fenced blocks with up to
three leading spaces. Fences nested in lists or quotations retain Markdown's code
presentation; their inner-language coloring is not composed yet. This Source
limitation does not change nested lists and quotations in Reading view.

Source views use the available viewport width and one column, independently of
reading width and one/two-page layout. **Menu → Settings** offers **Source → Line numbers** and **Reading → Focus marker**. Both indicators default to Off;
the separate display preferences are saved when state is enabled. Disabling the
focus marker keeps keyboard navigation and link selection active.


### Independent reading and source widths

Settings groups **Reading** and **Source** independently. **Reading width: Column** uses its configured column width per page; **Full** uses the available pane. **Pages: One / Two** remains an independent reading choice in both modes.
The reading focus marker stays in the Reading group.

**Source width: Column** wraps to the configured column width (plus the optional line-number gutter), **Full** wraps to the available pane, and **No wrap** keeps long physical lines unwrapped. Use Left/Right
in the focused source viewport to pan horizontally without moving the byte
anchor. Source remains one column regardless of the reading page choice. Syntax
colors and position are preserved; choices persist when state is enabled.
These settings affect reflowable text; fixed-page fit/zoom controls are unchanged.

## Graphical fonts

See [formula and graphical label fonts](graphic-fonts.md) for independent font choices in Settings.

## Find a moved book

In **Local books** or **Downloads**, select the missing book and choose **Find file**.
The same action is available in its local details card. Select the original file
at its new location in the file chooser, then choose **Open** to continue reading.
Reader keeps its library identity, supported saved reading/source positions and
OPDS provenance; opening a relinked download does not fetch it again. The full
path remains available in the existing inspector.

The previous file must be missing. The selected file must have the same size and
modification time; these checks reject obvious mismatches, but you must choose
the same book. An already indexed destination is a conflict, not an automatic
merge. Previous position files are retained. Conflicting legacy positions stop
the open and need resolution before Reader saves a new mark. Directory-based
comics and in-app rename/move are not part of this command. No disk-wide search,
file writes, root registration or automatic cleanup occurs.

## Rename and move library books

In **Local books** or **Downloads**, select a book and choose **Rename** or
**Move**. The same commands are available in its local details card.
**Rename** accepts one filename with its original extension; **Move** opens
**Select directory**, where **Current folder** confirms the destination. Reader
keeps the library record, OPDS acquisition and supported saved positions. An
active book is released and reopened at the same mark, with its codec and view.
A subsequently requested/opened document is never replaced by this restoration.

The destination must not exist. On Windows, Move also supports another filesystem
volume. A conflict or cancelled chooser preserves both books. A failed Rename retains its
name field and shows the error for correction. No roots, downloads or automatic
cleanup are added. Folder-based comics remain unsupported. These commands require
saved state and are disabled with `--no-state`.

For another volume, Reader copies through a private destination file, compares
its bytes in bounded chunks and preserves the source version before switching
the library location. The original is removed only after the verified copy and
catalogue update are recorded. Copy, verification or cleanup failures preserve
recoverable data and report the incomplete operation; another file is never
overwritten. Files with additional named data streams are refused rather than
dropping those streams during a cross-volume move.

An interrupted operation is checked against native file identity on restart.
Reader finishes a proven move or safely abandons one that never started. An
ambiguous result keeps the files and reports the paths; Reader does not guess
which file to replace or remove. A foreign lock or insufficient permissions is
reported without stopping another process. On Windows the operation also needs
write permission to flush the moved file; read-only files can be refused.

After confirmation, closing the dialog does not undo a filesystem operation that
has already been submitted. Cancel before confirmation to leave the file in place.

[Book typography](book-typography.md) describes paragraph defaults, authored styles, hyphenation and persisted settings.

## Named reading bookmarks

Press **Ctrl+D** while the reading pane is focused to save the current position.
**Alt+B**, or **Bookmarks** in the menu, opens this book's list. These defaults
apply to Standard, Vim and Emacs; Vim's Ctrl+B remains Previous page. The commands
`bookmark-add` (reading context) and `bookmarks` (global context) are configurable
in the existing keymap. Holding a key does not create repeated marks.

Use Up/Down, Home/End or PageUp/PageDown to select a mark, then Enter or **Open**
to jump. **F2 / Rename** edits its name; Enter saves, Escape cancels the edit.
**Delete** asks for confirmation; Escape keeps the mark. **Add** in the list saves
another mark and offers a name. Cancelling that name editor keeps the new mark
under its default name. Each row has a title and a bounded excerpt or view label.
The list scrolls in narrow windows; controls and draft names survive resize.

Marks retain logical text positions, original source bytes, table record/column,
or fixed-page identity and viewport. Opening a mark restores its representation
and decoding policy, without changing the separately saved width/layout choices.
Named marks require saved state; `--no-state` disables them. A pending source seek
or page load must finish before adding a mark. Changed files and unavailable
coordinates report an error and keep the stored mark.

For registered books, marks follow the catalogue publication ID through **Rename**,
**Move** and **Find file**, including downloaded books, without another download.
Unregistered files are identified by path and the version observed when opened;
register the file before moving it, or use the library's explicit Find file flow.
No automatic disk search matches unrelated copies. State is private to the selected
`--state-dir`; it is not written into the book or archive. The bounded atomic
`bookmarks/bookmarks.xml` file is separate from the last-read position.

Native dialogs use rounded frames with a bracketed title in the top edge and a shared shadow. Document info groups readonly filename/path fields with Copy path and Close actions. Open book uses the same native chooser frame. See [dialog appearance](dialog-appearance.md).
