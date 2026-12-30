# Reader

**A quiet, focused e-book reader for the terminal.** Read novels, technical books and comics in Windows Terminal, with text and illustrations rendered in their natural place.

| Light theme | Dark theme |
| --- | --- |
| ![Reader in the light theme](docs/images/reader-light.png) | ![Reader in the dark theme](docs/images/reader-dark.png) |

*Reader running in Windows Terminal, in light and dark themes, with* Alice’s Adventures in Wonderland *by Lewis Carroll, illustrated by Arthur Rackham.* [Free illustrated edition: Project Gutenberg ebook 28885](https://www.gutenberg.org/ebooks/28885).

[Русская версия](README.ru.md) · [Formats and limits](docs/formats.md) · [Architecture](docs/architecture.md) · [Developer guide](docs/developers.md)

Built with **[Portals](https://github.com/ttldtor/portals)**, the native C++ library behind Reader’s terminal interface.

## What Reader does

Read illustrated books and comics, search text, and resume at a saved position. The **F2** menu brings together library, appearance and reading settings. The local library works offline; OPDS provides browsing and acquisition from public catalogues.

## Supported formats

| Type | Supported files |
| --- | --- |
| Plain text | `.txt`, `.text` |
| Tables | [Bounded CSV/TSV viewing](docs/delimited-tables.md), with column pages and complete-cell details |
| Markup | Markdown (`.md`, `.markdown`), HTML/XHTML (`.html`, `.htm`, `.xhtml`) |
| E-books and documents | `.fb2`, `.fb2.zip` / `.zip` (FB2), `.epub`, `.chm`, `.doc`, `.docx`, `.odt`, `.rtf` |
| Kindle books | Unencrypted `.mobi`, `.azw` and `.azw3` |
| Fixed-page books | Unencrypted `.pdf`, `.djvu` and `.djv` |
| Comics and image books | `.cbz` / `.zip`, `.cbr` / `.rar`, `.cb7` / `.7z` and folders of PNG, JPEG, GIF or BMP images |

EPUB and Office documents use a limited formatting subset; encrypted books are unsupported. PDF and DjVu are rendered as fixed pages without text search or reflow; GIF comic pages are static. Bounded viewing is available for large text and CSV/TSV files. See [format support and limits](docs/formats.md) for encoding, navigation and image details.

## Browse your libraries

Open the **local library** to add book folders and search their catalogue. Reader scans a folder only when you request it; the catalogue remains on your device, and local books work offline. Connect to a **public OPDS 1.2** catalogue to browse feeds and acquire supported books over HTTP(S). OPDS access is explicit; local reading does not need a network connection. See the [usage guide](docs/usage.md) for saved catalogues, downloads and offline behavior.

Keep the same library entry and reading position when a registered book changes location. Use **Find file** for a file moved outside Reader, or **Rename / Move** to organize it inside Reader. Windows also supports verified moves between filesystem volumes. See [Reader 0.8.1](docs/releases/0.8.1.md) for behavior and limits.

## Reading features

- Reflowed text, table of contents, footnotes and internal links.
- [Book typography](docs/book-typography.md): configurable first-line indents and paragraph spacing, justified defaults and native Russian/English hyphenation. Authored geometry and separate source settings keep their priority.
- One-page or two-page reading for text, PDF, DjVu and comics, with automatic narrow-window fallback.
- Literal text search and saved reading positions.
- Two light and two dark palettes, plus automatic appearance; Standard, Vim and Emacs keymaps.
- SIXEL illustrations rendered in the terminal beside the book text.
- Native [math and Mermaid trees](docs/markdown.md#optional-native-graphics-experimental), plus optional [sampled plots](docs/markdown.md#optional-sampled-plots-experimental) in Markdown, with readable source fallback.
- Experimental native [chemical formulae and hydroxyl-substituted benzene rings](docs/chemistry.md), with an optional C++ component and readable source fallback.
- A standalone C++23 [MOBI6/KF8 core](libs/mobi/README.md).

### Two-page reading

Choose **Two pages** in **Menu → Settings** for a side-by-side spread. Text flows
down the left page and then the right; **PageDown / PageUp** turns a complete
spread. Text pages have a thin divider in the blank gutter, so their boundary
stays visible without covering text or illustrations.

The mode works with plain text, source code, e-books, PDF, DjVu and comics. Narrow windows temporarily show one page and hide the text
divider; the saved two-page choice returns when space permits. CSV/TSV keeps
its separate table view.

| Two-page view — light theme | Two-page view — dark theme |
| --- | --- |
| ![Alice in two-page reading, light theme](docs/images/reader-two-page-light.png) | ![Alice in two-page reading, dark theme](docs/images/reader-two-page-dark.png) |

*The illustrated Alice edition shown above, opened as a two-page spread. These
images render captured Reader terminal cells and SIXEL output; they are not
desktop screenshots.*

### Views and Markdown graphics

In Markdown, **Shift+F4** switches between reading and highlighted source while preserving position. Reading and source widths are configured separately; line numbers and the reading focus marker are optional. Formula and diagram-label fonts can be selected independently from the bundled Serif, Sans and Mono faces.

[Formulas and Mermaid trees](docs/markdown.md#optional-native-graphics-experimental) and [plots](docs/markdown.md#optional-sampled-plots-experimental) are limited experimental Markdown extensions. Enable them separately when building from source; unsupported constructs remain readable as source.

## Build and open a sample

Reader runs on **Windows x64** or **Linux x64 in WSL2**. You need a C++23 compiler, CMake 3.25 or newer, Ninja, a compatible **[Portals SDK 0.16.0 or newer](https://github.com/ttldtor/portals/releases/tag/v0.16.0)** with SIXEL support, and a terminal that supports SIXEL graphics. The first CMake configure downloads pinned dependencies and needs network access.

In a Visual Studio Developer PowerShell, with the Portals SDK installed:

```powershell
git clone https://github.com/ttldtor/reader.git
cd reader
cmake --preset windows-release -DPortals_DIR="C:/SDK/Portals/lib/cmake/Portals" -DREADER_BUILD_TESTS=OFF
cmake --build --preset windows-release --target reader -j 2
.\build\windows-release\reader.exe .\samples\demo.fb2
```

Replace `C:/SDK/Portals/lib/cmake/Portals` with the directory containing `PortalsConfig.cmake`. For WSL2 commands, SDK setup, tests and dependency details, see the [developer guide](docs/developers.md).

## Useful keys

| Key | Action |
| --- | --- |
| `F2` | Open the menu and find reading, library and appearance settings. |
| `Ctrl+O` | Open a book. |
| `Ctrl+D` / `Alt+B` | Add a named reading bookmark / open its list. |
| `F1` | Open the local library. |
| `F4` | Open the table of contents. |
| `Ctrl+F` | Find text in the current book. |
| `F12` | Cycle automatic appearance and the four palettes. |
| `Shift+F4` | Switch Markdown reading/source views, or CSV/TSV table/source views. |
| `F10` | Quit Reader. |

See the [detailed usage guide](docs/usage.md) for navigation, keymaps, libraries, OPDS, formats and their limits.

## License

Reader's original code is available under the [Boost Software License 1.0](LICENSE.txt). Third-party components and adapted MOBI code retain their own terms; see [third-party notices](THIRD_PARTY_NOTICES.md) and [MOBI provenance](libs/mobi/NOTICE.md).
