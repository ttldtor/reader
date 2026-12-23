# Reader

**A quiet, focused e-book reader for the terminal.** Read novels, technical books and comics in Windows Terminal, with text and illustrations rendered in their natural place.

| Light theme | Dark theme |
| --- | --- |
| ![Reader in the light theme](docs/images/reader-light.png) | ![Reader in the dark theme](docs/images/reader-dark.png) |

*Reader running in Windows Terminal, in light and dark themes, with* Alice’s Adventures in Wonderland *by Lewis Carroll, illustrated by Arthur Rackham.* [Free illustrated edition: Project Gutenberg ebook 28885](https://www.gutenberg.org/ebooks/28885).

[Русская версия](README.ru.md) · [Formats and limits](docs/formats.md) · [Architecture](docs/architecture.md) · [Developer guide](docs/developers.md)

Built with **[Portals](https://github.com/ttldtor/portals)**, the native C++ library behind Reader’s terminal interface.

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

See [format support and limits](docs/formats.md) for details such as encoding, navigation and image support.

## Browse your libraries

Open the **local library** to add book folders and search their catalogue. Reader scans a folder only when you request it; the catalogue remains on your device, and local books work offline. Connect to a **public OPDS 1.2** catalogue to browse feeds and acquire supported books over HTTP(S). OPDS access is explicit; local reading does not need a network connection. See the [usage guide](docs/usage.md) for saved catalogues, downloads and offline behavior.

## Reading features

- Reflowed text, table of contents, footnotes and internal links.
- One-page or two-page reading for text, PDF, DjVu and comics, with automatic narrow-window fallback.
- Literal text search and saved reading positions.
- Two light and two dark palettes, plus automatic appearance; Standard, Vim and Emacs keymaps.
- SIXEL illustrations rendered in the terminal beside the book text.
- Native [math and linear Mermaid diagrams](docs/markdown.md#optional-native-graphics-experimental), plus optional [sampled plots](docs/markdown.md#optional-sampled-plots-experimental) in Markdown, with readable source fallback.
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

## Build and open a sample

Reader runs on **Windows x64** or **Linux x64 in WSL2**. You need a C++23 compiler, CMake 3.25 or newer, Ninja, a compatible **[Portals SDK 0.13.0 or newer](https://github.com/ttldtor/portals/releases/tag/v0.13.0)** with SIXEL support, and a terminal that supports SIXEL graphics. The first CMake configure downloads pinned dependencies and needs network access.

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
| `F1` | Open the local library. |
| `F4` | Open the table of contents. |
| `Ctrl+F` | Find text in the current book. |
| `F12` | Cycle automatic appearance and the four palettes. |
| `F10` | Quit Reader. |

See the [detailed usage guide](docs/usage.md) for navigation, keymaps, libraries, OPDS, formats and their limits.

## License

Reader's original code is available under the [Boost Software License 1.0](LICENSE.txt). Third-party components and adapted MOBI code retain their own terms; see [third-party notices](THIRD_PARTY_NOTICES.md) and [MOBI provenance](libs/mobi/NOTICE.md).
