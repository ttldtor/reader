# Developer guide

`python tests/downloaded_books_smoke.py --help` describes the focused downloaded-book UI check. It uses a built Reader, an original loopback acquisition and bounded original SQLite fixtures to cover both palettes, narrow/wide resize, paging/search, missing/restored copies, card/path/local open and offline restart. It preserves the clipboard and records actual terminal-cell evidence; it does not compile or access user libraries.


`python tests/document_heading_smoke.py --help` describes focused document-heading checks: light/dark, narrow/wide/resize, Unicode, Markdown reading/source modes and read-only filename/path scrolling. It uses an existing executable and records actual terminal-cell captures without rebuilding.

## Native build

`python tests/csv_smoke.py --help` describes the focused native table smoke
runner. With `--exe` and a new `--evidence-dir`, it captures light/dark windows,
Shift+F4 switching, context-only controls, full short-cell previews and focus
after a narrow column pager disappears on resize,
Prev/Next, pointer selection, narrow layout, cross-format file opening, later column pages, complete-cell
  parts, UTF-16 BOM input, explicit Windows-1251 choice and a valid 160 MiB source under a 128 MiB admission root.
  Table/text roundtrips cover literal quotes and physical lines, malformed TSV,
  narrow layout, encoding preservation and bounded text paging of that large source.
`--conpty-dll` optionally selects an existing Windows runtime. It closes only
its own children, removes the generated large fixture, retains transport
evidence and reports exit codes. Captures do not measure RSS or physical pixels.

The bounded delimited-table targets are `reader_csv_file_tests` and
`reader_csv_window_model_tests`; `reader_portals_host_tests` also covers real
finite-table preparation, model replacement, column pages, full cells and input.
See [CSV and TSV tables](delimited-tables.md) for the source/model ownership
contract. These targets require a coherent installed Portals SDK with sealed
document read sessions and `DocumentDecoderOptions::rejectNul`.

Use a Visual Studio Developer PowerShell configured for the installed C++ toolset. Required tools are a compiler with C++23 support, Ninja, and CMake supporting preset schema 6. No machine-specific Visual Studio installation path is part of the project commands.

```powershell
cmake --preset windows-debug -DPortals_DIR="C:/SDK/Portals/lib/cmake/Portals"
cmake --build --preset windows-debug
ctest --preset windows-debug

cmake --preset windows-release -DPortals_DIR="C:/SDK/Portals/lib/cmake/Portals"
cmake --build --preset windows-release
ctest --preset windows-release
```

Reader defaults to `READER_PORTALS_PROVIDER=PACKAGE` and requires an installed SDK exporting `portals::core` and `portals::sixel`, including mixed-document paragraph/link APIs and `ImageViewport`. `Portals_DIR` identifies the package configuration directory; the paths above are examples. Build and install the matching Portals configuration first. Reconfigure into a fresh directory after changing SDK/compiler/configuration; a nominal package version alone does not establish API or ABI compatibility.

For SDK development, `-DREADER_PORTALS_PROVIDER=SOURCE -DREADER_PORTALS_SOURCE_DIR=/path/to/portals` builds an explicit local checkout. No older source snapshot is downloaded implicitly. This mode is useful during development, while release qualification uses a separate installed-package consumer. Other dependencies retain their pinned source archives and hashes.

Presets place outputs in `build/windows-debug` and `build/windows-release`. Use a separate build directory for other compilers or incompatible options. Do not reuse a build directory with a different generator or toolset.

CMake FetchContent downloads pinned archives and verifies their hashes. The dependency declarations are in `cmake/Dependencies.cmake`; standalone upstream miniz provides ZIP support; statically linked BSD libarchive 3.8.11 supplies RAR4/RAR5 and 7zip readers. Pinned liblzma 5.8.4 (0BSD) is the only enabled external codec; system codec discovery and dependency tools are disabled. Local source overrides can use CMake's `FETCHCONTENT_SOURCE_DIR_<NAME>` cache variables, but an override changes the source actually tested and must be recorded with verification results. Runtime book loading needs no network or Python installation. PDFium is a separately pinned shared runtime, described below.

OPDS uses [Boost 1.93.0](https://github.com/boostorg/boost/releases/tag/boost-1.93.0).
CMake selects Asio, Beast and URL and their prerequisites from the checked
archive in [OpdsDependencies.cmake](../cmake/OpdsDependencies.cmake).
Beast parses HTTP/1.1 over Asio, including TLS streams. Windows HTTPS uses
Schannel through SSPI with the Windows trust store and chain revocation checks.
On Linux, Mbed TLS verifies certificates against a system CA bundle.
Set `READER_HTTP_CA_BUNDLE` to an existing bundle at configure time to
override detection on Linux. Keep HTTPS verification enabled when testing.
The transport supports HTTP/1.1 with TLS 1.2 or newer for HTTPS.
Local document loading starts no network requests or helper processes.
For the TLS loopback tests, install the OpenSSL command-line tool on PATH.
Native CI checks that the platform test is registered. Reader does not run
OpenSSL when opening documents or accessing a catalogue.

Mbed TLS 3.6.6 accepted RSA and ECDSA with TLS 1.3 and ECDSA with TLS 1.2 in
the interoperability checks. The TLS 1.2 RSA fixture succeeded with
`rsa_pkcs1_sha256`. A TLS 1.2 server choosing RSA-PSS signature scheme
`0x0804` failed negotiation in this configuration. Reader reports a connection
error without disabling certificate validation or lowering the TLS minimum.

## Linux / WSL2 build

Use a WSL2 Ubuntu shell in Windows Terminal with GCC 13 or newer, Ninja, CMake 3.25 or newer and Python 3. Configure and build from the project directory using `linux-debug` and `linux-release`. These presets use Linux GCC and keep their output separate from the Windows presets.

```sh
cmake --preset linux-debug -DPortals_DIR="$HOME/sdk/portals/lib/cmake/Portals"
cmake --build --preset linux-debug -j 4
ctest --preset linux-debug

cmake --preset linux-release -DPortals_DIR="$HOME/sdk/portals/lib/cmake/Portals"
cmake --build --preset linux-release -j 4
ctest --preset linux-release
```

The CLI process suite starts many fresh Reader processes. Its CTest timeout is
30 seconds by default. Instrumented builds can set
`-DREADER_CLI_TEST_TIMEOUT=120` when sanitizer startup makes the aggregate suite
slower; individual subprocess checks retain their own timeout. This changes test
scheduling only, not parsing or highlighting resource limits.

## Standalone MOBI library

The [MOBI core guide](../libs/mobi/README.md) documents a separate build and install.
`mobi::core` requires only C++23 and the standard library. Root Reader tests include
five core suites when `MOBI_BUILD_TESTS=ON` (the default with Reader tests enabled).
For a library-only build, configure `libs/mobi` directly; this does not configure or
download Reader dependencies. An installed-package check in
`libs/mobi/tests/consumer` uses `find_package(mobi CONFIG REQUIRED)` and tests the
public typed error without accessing a book file, terminal or user state.

When changing this boundary, verify standalone Debug/Release builds, installation
and a separate consumer as well as Reader integration. Run malformed-input and
mutation tests under an available address/undefined-behavior sanitizer. Keep real
book corpora private unless redistribution terms have been checked. Fixture
provenance is documented beside the committed original test books.

## Library row interaction checks

`python tests/library_rows_smoke.py --help` documents the focused native row
check. Supply an existing `--exe` and a new `--evidence-dir`; the helper never
builds Reader. The default matrix covers dark/light, 48/112 columns and 28 rows.
`--scope local|opds|all`, `--theme dark|light|all`, `--columns 48|112` and
`--rows 20|28` restrict the check. Windows can select an existing modern
ConPTY with `--conpty-dll`; Linux uses its PTY backend.

The local scenario creates 138 original files, including two formats of one
publication, crosses the 100-result database boundary, and verifies two-line
selection, PageUp/PageDown, wheel, resize and title/metadata mouse activation.
The loopback OPDS scenario mixes single-line folders with two-line publications
and verifies that a metadata click chooses the correct publication without
following a folder or downloading a book. All state belongs to the new evidence
directory; children and listener are closed automatically. No public catalogue or
user library is accessed. Output retains VT bytes, input traces, reconstructed
color/text frames and summary JSON; it does not qualify physical terminal pixels
or FPS. Exit status is 0 for pass/help, 1 for runtime/assertion/I/O failure and 2
for invalid arguments. `--help` needs no working inputs and has no side effects.

## OPDS acquisition checks

`python tests/opds_acquisition_smoke.py --help` documents a focused check of the
Open/Download contract, including a fresh Reader process. Pass an existing `--exe` and a new `--evidence-dir`;
`--theme dark|light|all` and `--columns 48|112` restrict the default four-profile
matrix; `--rows 20|28` selects terminal height (default 28). Initial cards also
check the toolbar rule and blank interval before Description. `--conpty-dll` selects an existing modern Windows runtime; Linux uses PTY.
No build or public network request is performed. Original loopback FB2 bytes,
database, downloads and hidden children belong only to the new evidence directory.

The check verifies list/card captions, cached reopening with the book endpoint
set to reject unexpected requests, unchanged cached bytes/acquisition records,
missing files and deletion after an Open snapshot. The dark 48-column profile
also temporarily renames an acquisition table in its own fixture database:
optional availability hints must fall back to Download, an explicit storage error
must retain the page, and restoring the table must allow recovery. A finally
block restores the table. Children and listener are closed automatically.
Retained VT/input traces, request logs, cell/color frames and summary JSON are
reconstructed output, not physical terminal pixels or FPS. Exit codes: 0 pass/help,
1 assertion/runtime/I/O failure, 2 invalid arguments. Help needs no working inputs
and creates no fixtures. The existing OPDS UI group includes the narrow dark
acquisition check; it does not add another native build.

## Checks

CTest is the entry point for focused native tests. Keep checks appropriate to the changed contract:

| Area | Required observations |
| --- | --- |
| Formats | Successful loads with pictures, source-order/contents/notes assertions, malformed/DRM inputs and resource bounds. |
| Search | Immutable paragraph pins, thread-safe lazy projection, admission/query bounds, exact match mapping through reflow, query cancellation and source replacement. |
| SDK adapters/layout | Bounded fragments, canonical-byte parity, grapheme/link anchors, presentation revisions, paragraph policies, root admission and owner lifetime; SDK viewport tests cover rendered geometry. |
| Images | Valid/invalid data, decoder allocation admission, alpha compositing, scaling/cropping, final-alias credit release and rejection rollback. |
| Native SDK session | Exclusive owner, text plus SIXEL, exact geometry-change reopen, partial output/cleanup and preserved UI/domain state. Legacy adapter checks remain separate. |
| PDF sources | Native page geometry/title/outline, owning RGB and admission-before-allocation, corrupt/protected inputs, source changes, limits, cancellation and serialized native calls. |
| Comic sources | Natural order; eager bounded metadata / lazy page bytes; empty, encrypted, corrupt, unsafe/duplicate paths, CRC, symlink and mutation failures. |
| Page model and view | Latest-intent publication, mailbox retry, retirement, pinned-owner byte accounting, fit/zoom/pan geometry, viewport-only crop allocation and tiny windows. |
| CLI and state | Help without a book, argument errors, inspect without interactive UI, state identity/invalidation and explicit preference overrides. |

A headless terminal test can establish protocol bytes and ownership behavior. Synthetic scroll fixtures that reduce 24 covered cells to 6 measure cleared terminal cells, not frame rate or physical display performance. It does not establish how a physical Windows Terminal session renders those bytes. In the intended terminal, check mixed text/pictures, scrolling to and through pictures, resize, focus traversal, the responsive Commands catalog, path-field opening, contents/note jumps, back navigation, exit and restored terminal modes. Changing font geometry requires another session query or explicit cell-size override.

The implementation targets Windows Terminal, either directly on Windows or through a native Linux process in WSL2. Linux PTY checks exercise protocol and input handling; they do not establish support for Termux or another terminal host. Synchronized output uses the [Windows Terminal synchronized-output sequence](https://learn.microsoft.com/en-us/windows/console/console-virtual-terminal-sequences#synchronized-output).

## API documentation

Install Doxygen, then configure with documentation enabled:

```powershell
cmake --preset windows-debug -DREADER_BUILD_DOCS=ON
cmake --build --preset windows-debug --target reader_docs
```

Open `build/windows-debug/docs/html/index.html`. The Doxygen template is `docs/Doxyfile.in`; it includes public headers and these Markdown guides. Review warnings and generated pages when changing a public interface. An installed Doxygen executable and a configured target are prerequisites; a template alone is not a successful documentation build.

## Dependency changes and distribution

Keep version pins and archive hashes together. A dependency upgrade must recheck its license, archive behavior and resource limits. Reader uses standalone upstream miniz for ZIP reading; the dependency declarations and verified archive hash are in `cmake/Dependencies.cmake`.

[Third-party notices](../THIRD_PARTY_NOTICES.md) identify the source licenses and material needed for distribution; the inventory does not itself verify a packaged executable.

Keep local test evidence and machine-specific helper scripts outside user-facing documentation and release packages. Do not copy unrelated dependency examples or test books into a distribution without checking their separate terms.

## Developer tool catalog

| Program | Purpose and help |
| --- | --- |
| `python tools/ci/select_checks.py --help` | Select focused keymap/preferences or full native checks from a Git commit range; writes a CI output file. Exit 0 success/help, 1 Git/I/O error, 2 arguments. |
| `python tools/ci/check_docs.py --help` | Check relative documentation file links; reads only. Exit 0 success/help, 1 missing link, 2 arguments. |
| `python tools/ci/fetch_portals.py --help` | Download or unpack a SHA-256-pinned Portals SDK/source into a new directory; exit 0 success/help, 1 archive/I/O/hash error, 2 arguments. |
| `python tools/release/package.py --help` | Build and smoke-check a portable release archive from an existing Release build; writes a new output directory. Exit 0 success/help, 1 packaging/smoke error, 2 arguments. |
| `python tools/ci/test_release_helpers.py` | Run isolated helper contract tests; no builds, network or user state. Exit 0 pass, 1 failure. |
| `reader --help` | End-user CLI, input formats, preferences, limits, exit statuses and local state side effects. |
| `reader --inspect BOOK` | Parse a local book and report document/navigation counts without opening a terminal session or writing reading state. |
| `reader --list-code-languages` | List built-in language/format/family identifiers without book I/O or state. |
| Portals `tools/generate_syntax_catalog.py --help` | The SDK producer owns the shared language, keyword, alias and numeric-style data. Reader consumes the installed metadata API; it no longer keeps a generated copy. Regeneration is performed in the matching Portals checkout. |
| `python3 tests/posix_smoke.py --help` | Linux-only PTY checks. Run with `--exe build/linux-release/reader --evidence-dir NEW_DIRECTORY`; records private fixtures, VT captures and JSON, returns 0 for pass/help, 1 for a runtime/assertion failure and 2 for argument errors. The evidence directory must not exist. Only owned child process groups are closed; no GUI is opened. |
| `python tests/comic_smoke.py --help` | Windows ConPTY / Linux PTY comic interaction checks. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional Windows `--conpty-dll FILE` selects an existing modern runtime. Creates private state/VT/text/JSON evidence and only owned hidden child processes; no GUI. Exit 0 pass/help, 1 runtime/assertion failure, 2 usage error. Checks navigation, zoom, pan, previous-page bottom landing, queued scrolling during page preparation, configurable wheel distance, contents/history, tiny resize, EPUB switching, folder reading and bookmark restoration; does not judge physical pixels. |
| `reader_pdf_comparison_tests --help` | [Compare PDF engines](pdf-comparison.md) on scans, mixed pages or one local `--file FILE`. No argument runs the local corpus. Exit 0 on success or help, 1 on error, 2 on usage. Temporary fixtures are removed on exit. Сравнение PDF в одном процессе на тестовых сканах или файле `--file FILE`. Справка доступна на двух языках. |
| `python tests/pdf_smoke.py --help` | Windows ConPTY / Linux PTY PDF interaction checks. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional Windows `--conpty-dll FILE` selects an existing runtime. Help requires no executable and writes no evidence. Creates original private PDF/state/VT/JSON fixtures and only owned hidden child processes; no GUI or user state. Checks fixed-page navigation, outline/page contents, fit/zoom/pan, format replacement, resize, hidden images, positions and orderly exit. Exit 0 pass/help, 1 runtime/assertion failure, 2 usage error. Protocol captures do not judge physical terminal pixels. |
| `python tests/text_smoke.py --help` | Windows ConPTY / Linux PTY plain-text checks. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`, optional `--conpty-dll FILE`. Creates only original private text/state/VT/JSON fixtures and owned hidden children. Checks reflow/literal indentation, Unicode/legacy decoding, automatic and ambiguous choices, modal keyboard/wheel navigation, search and separate bookmark policies. Exit 0 pass/help, 1 runtime/assertion failure, 2 usage error; no GUI or user state. |
| `python tests/search_smoke.py --help` | Windows ConPTY / Linux PTY literal-search interaction checks. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional `--conpty-dll FILE` selects an existing Windows runtime. Creates original EPUBs and private VT/text/JSON, never reading state or GUI windows. Exit 0 pass/help, 1 runtime/assertion failure, 2 usage error. Checks next/previous, Unicode, no-match, commit/cancel, compact resize, source replacement and orderly exit. |
| `python tests/reader_ui_smoke.py --help` | Windows ConPTY / Linux PTY chrome checks. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`, optional Windows `--conpty-dll FILE` and `--scenario document-open`, `commands`, `contents`, `themes`, `keymaps`, `library`, `opds`, `details`, `ux`, `settings`, `chooser`, `source` or `all` (default). The document-open group verifies visible TXT, FB2 and Markdown content, including a TXT fixture with control characters. On Windows a two-process Python probe checks job accounting before each Reader session is required to remain a single process through exit. Counts include exited children within the job. After each document becomes visible the observer reads the effective Windows dynamic code policy. Reader requires ProhibitDynamicCode without thread opt-out or remote downgrade at startup and exits with code 4 if unavailable. This prevents generating dynamic code or modifying existing executable code after the policy takes effect. It does not sandbox file access or prevent reuse of existing code. Linux checks display only. These observations cannot rule out in-process execution or actions delegated to unrelated processes. Checks status separation, command capability/shortcut consistency, alignment, notice/editor cancellation, menu scrolling, format replacement, full-page activation and wide/narrow contents navigation by keyboard and mouse. The library group uses synthetic FB2 files and checks catalogue interactions without touching user books. The ux group checks clean reading defaults, on-demand path/folder/catalogue forms, cancellation, focus and delayed-save navigation at48/80/144 columns in both themes. The details group checks local and remote descriptions/covers, card-only state preservation, focus/scroll/reopen, error/cancellation paths and explicit acquisition with original fixtures. The OPDS group runs a loopback HTTP server with original feed and book fixtures, checks saved catalogue management and persistence, navigation, search, download, cancellation and local metadata, then closes only its own server and child processes. The keymaps group exercises profile routing, reload and fallback with synthetic books. The chooser group creates 2500 directories and 17000 unsupported files, checks complete paging and a Unicode filename query beyond legacy limits, Back/Up selection and page restoration, Home, type-policy switching, cancellation/focus and native-path activation at48/144 columns. Real bidirectional and rapid resizing checks page/selection, applied query and unfinished editor text/focus across scene recreation. The source group checks native C++/JSON colors, Unicode source paths, chooser admission, recent persistence and source-specific exact positions in both themes. The settings group checks menu discovery, native appearance preview/apply/cancel, persistence, resize and recovery-close without changing the book or leaking modal navigation. The themes group supplies synthetic OSC10/11 replies and checks fallback, manual precedence, cached F12 switching, editor focus and persistence. Creates original fixtures and private VT/text/color/JSON evidence with owned hidden processes; no GUI or user state. Exit0 pass/help,1 runtime/assertion/I/O failure,2 usage error. Colors reconstruct captured VT cells, not physical terminal pixels. |
| `python tests/http_windows_loopback.py --help` | Windows Schannel checks with `--client BUILD/reader_http_windows_client.exe`. The optional `--openssl FILE` and `--evidence-dir NEW_DIRECTORY` select the OpenSSL command (default PATH) and enable logs. Uses temporary certificates without changing the trust store. Exit 0 pass/help, 1 failure, 2 usage error. |
| `reader_http_windows_client --help` | Test helper taking MODE URL. Loopback modes use HTTPS with default total/connect budgets of 5/2 seconds. Only explicit `--public-get` and `--public-header-limit` contact a selected HTTPS robots.txt URL. Prints checks, writes no files. Exit 0 pass/help, 1 contract failure, 2 usage error. |
| `python tests/http_tls_loopback.py --help` | Linux Mbed TLS checks with `--client BUILD/reader_http_tls_client`. OpenSSL is required for local test certificates and the RSA fixture. `--openssl FILE` overrides PATH. Optional `--evidence-dir NEW_DIRECTORY` retains logs. `--skip-system-ca` is for testing this adapter outside Linux. Temporary keys are removed, the trust store stays unchanged. Exit 0 pass/help, 1 failure, 2 usage error. |
| `reader_http_tls_client --help` | Linux test helper for the preceding script. Takes MODE HOST PORT CA_FILE, contacts loopback only, writes no files. The default total and connection timeouts are 10 and 5 seconds. Exit 0 pass/help, 1 contract failure, 2 usage error. |
| `python tests/opds_navigation_smoke.py --help` | Focused loopback OPDS keyboard, failure/retry and depth checks on an existing executable; a compact subset also runs through `reader_ui_smoke.py --scenario opds`. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`, optional `--conpty-dll FILE`, and `--scenario navigation\|errors\|depth\|all` (default all). Checks48/112 columns, both themes and Standard/Vim/Emacs; writes owned VT/input/text/color/JSON evidence, never public catalogue traffic or user state. Exit0 pass/help,1 failure,2 usage error. RU: целевая проверка навигации OPDS, ошибок, Retry и вложенности; только локальный сервер и свои процессы. Кадры восстанавливаются из реального вывода, физические пиксели терминала не проверяются. |
| `python tests/width_keyboard_smoke.py --help` | Width shortcuts and Settings keyboard focus at wide and narrow sizes. Requires `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional `--conpty-dll FILE` and `--theme both|light|dark` (default both). Creates private fixtures, state and VT/JSON evidence; closes owned children and preserves the clipboard. Help writes nothing and needs no executable. Exit 0 pass/help, 1 failure, 2 usage error; transport frames do not verify physical pixels. |
| `python tests/width_modes_smoke.py --help` | Native independent Reading and Source width checks. Requires `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional `--conpty-dll FILE` and `--theme both|light|dark` (default both). Uses private fixtures and state, records VT/JSON evidence, closes owned children and preserves the clipboard. Help writes nothing and needs no executable. Exit 0 pass/help, 1 failure, 2 usage error; transport frames do not establish physical pixel fidelity. |
| `python tests/source_view_options_smoke.py --help` | Native Source width, line numbers and reading focus marker checks in light/dark themes. Requires `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional `--conpty-dll FILE`. Creates private fixtures, state and VT/JSON evidence; closes owned children and preserves the clipboard. Help writes nothing and needs no executable. Exit 0 pass/help, 1 failure, 2 usage error; transport output does not establish physical pixel fidelity. |
| `python tests/markdown_source_smoke.py --help` | Focused Markdown Reading/Source and document-information checks. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional Windows `--conpty-dll FILE`. `--scenario basic`, `large`, or `all` selects narrow light/dark mode switching, filename/path information, position round trips and large original inputs. Creates private fixtures/state and transport evidence, exits owned children, leaves user state/clipboard untouched. Help needs no executable and writes nothing. Exit 0 pass/help, 1 assertion/runtime/I/O failure, 2 usage error. Transport frames do not establish physical pixel fidelity. |
| `python tests/markdown_layout_smoke.py --help` | Focused Markdown layout transport checks through owned Windows ConPTY / Linux PTY children. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional Windows `--conpty-dll FILE` selects an existing runtime. Checks tables, nested lists/quotes and code wrapping at 48/80/120 columns in dark/light themes, wide two-page reading and original large inputs. Creates private fixtures/state and VT/text/color/JSON evidence; records first-view time and owned-process peak RSS when available without a fixed memory threshold. Help needs no executable and writes nothing. Exit 0 pass/help, 1 runtime/assertion/I/O failure, 2 usage error. Reconstructed transport frames do not establish physical terminal pixel fidelity. |
| `python tests/two_page_smoke.py --help` | Focused Windows ConPTY / Linux PTY two-page checks. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional Windows `--conpty-dll FILE` selects an existing runtime. Requires native PDF/DjVu support. Checks Settings persistence, consecutive native TXT/FB2/EPUB text columns, PDF/DjVu/CBZ adjacent pages, odd terminal spreads, both themes, narrow fallback and wide restoration. Creates original fixtures, private state and VT/text/color/JSON evidence through owned hidden processes. Exit0 pass/help,1 runtime/assertion/I/O failure,2 usage error. Transport reconstruction does not verify physical pixels. |
| `python tests/native_smoke.py --help` | Windows-only headless ConPTY regression harness. Creates only its own child processes and test artifacts; no desktop window is opened. Includes preserved TXT wrapping from wide and narrow startup sizes without keyboard input, navigation after resizing, and a delayed cell reply that changes the viewport during native opening. Python is a test dependency, not a Reader runtime dependency. |
| `python tests/djvu_smoke.py --help` | Windows ConPTY / Linux PTY DjVu interaction checks. Run with `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; optional Windows `--conpty-dll FILE` selects an existing runtime. Help requires no executable and writes no evidence. Uses the committed original DjVu sample and private state/VT/JSON evidence with only owned hidden child processes; no GUI or user state. Checks fixed-page navigation, outline/page contents, subsampling, fit/zoom/pan, format replacement, resize, positions and orderly exit. Exit 0 pass/help, 1 runtime/assertion failure, 2 usage error. Protocol captures do not judge physical terminal pixels. |

Проверка двух страниц: `python tests/two_page_smoke.py --help` показывает справку
без исполняемого файла и записи результатов. Для запуска нужны `--exe BUILD/reader[.exe]`
и новый каталог `--evidence-dir NEW_DIRECTORY`; в Windows необязательный
`--conpty-dll FILE` выбирает установленную среду ConPTY. Проверяются TXT, FB2, EPUB,
PDF, DjVu и CBZ, обе темы, узкое окно и восстановление выбора. Сохраняются только
собственные фикстуры, состояние и VT/text/color/JSON; закрываются только собственные
скрытые процессы. Коды: 0 — успех/справка, 1 — ошибка проверки, выполнения или I/O,
2 — ошибка аргументов. Реконструкция протокола не проверяет физические пиксели терминала.

The CTest-owned `tests/cli_tests.py` helper receives the built executable and sample directory from CMake. It returns nonzero for process-contract failures. Tests never use a user's actual reading-state directory.

### DjVu checks

DjVu unit suites cover signature dispatch, bundled and single-page indexes,
outline destinations, rotation/gamma, automatic and explicit subsampling,
composition rasters, independent concurrent/cancelled renders, source changes,
resource bounds and typed failures for external includes and unsupported codecs.
The original committed sample covers three black-and-white, color and compound
pages with an authored outline. The PTY/ConPTY interaction check is
`python tests/djvu_smoke.py --help`; it uses the committed sample and private
state/VT/JSON evidence, creates only owned hidden child processes, and opens no
GUI. Help needs no executable and writes no evidence. Exit 0 means pass/help,
1 runtime/assertion failure and 2 usage error. Protocol captures do not judge
physical terminal pixels.


See [Markdown reading](markdown.md) for table navigation, block presentation and
large-input limits.

`reader.markdown` covers native Markdown callbacks, ownership and limits;
`reader.local_documents` exercises actual loading, local/remote image policy,
URI/symlink containment, exact aggregate bounds and the existing SIXEL encoder.
`reader.markdown_inline` covers delimiter matching, code spans, autolinks,
reference normalization, literal escapes and limits. `reader.parse_budget`
checks exact fits and rejected operations. Markdown uses Unicode 17.0.0
[CaseFolding.txt](https://www.unicode.org/Public/17.0.0/ucd/CaseFolding.txt)
(common and full mappings encoded as UTF-8) and
[UnicodeData.txt](https://www.unicode.org/Public/17.0.0/ucd/UnicodeData.txt)
(adjacent punctuation and symbol code points coalesced into ranges).
When refreshing these tables, verify source digests, regenerate the sorted
arrays in `markdown_unicode.hpp` and refresh the inventory and license.

Standalone HTML/XHTML regressions are part of `reader.local_documents` and
`reader.cli`: actual format dispatch, namespace/entity and empty-element rules,
tolerant HTML versus malformed XML, local CSS/no style leak, Unicode/escaped asset
names, explicit legacy HTML decoding, fragment-only navigation and aggregate
source/CSS/image exact-fit limits. Existing container tests cover the default-off
navigation option. `samples/format-original.html` and `.xhtml` are original local
examples using the existing `format-picture.png` raster.

`reader.chm_archive` covers ITSF/ITSP directory and LZX section access;
`reader.lzx` covers decompression bounds. `reader.office_package` checks stable XML
ownership, namespace rebinding, ZIP
path/duplicate/CRC guards, exact and one-byte-short resource limits, admission
before image payload failure, and opt-in writer bounds. `reader.compound_file` and
`reader.doc` exercise the committed original `samples/format-original.doc` without
a converter; `reader.cli` checks DOC extension/content dispatch. `reader.docx`
exercises
original OPC packages including custom main-part paths, Strict namespaces,
style inheritance, notes/bookmarks, drawings, lists/tables and malformed inputs.
No Office installation or converter is used by these tests. Original fixtures
are produced in memory with the existing miniz test dependency.

`python tools/generate_office_samples.py --help` documents the original Office
sample generator. `--output-dir DIR` defaults to this checkout's `samples`;
`--format docx`, `odt`, `rtf` or `all` selects the original .docx/.odt/.rtf samples, replacing that generated
file atomically. It reads only the existing original `format-picture.png` and
uses Python's standard ZIP/XML helpers; it performs no download/conversion/UI or
reading-state work. Exit0 means generated/help,1 input/write failure,2 usage error.
`python tests/doc_smoke.py --help` documents the owned DOC terminal check. It reads the original binary sample and verifies SIXEL transport, bookmark/note navigation, contents, text search and restored reading state on Windows ConPTY or Linux PTY; `--evidence-dir` must name a new private directory. No office application or desktop window is started. Captured transport is not physical-pixel acceptance.

`reader.cli` verifies help without file creation and inspects the generated DOCX/ODT/RTF.

The reader.odt test exercises original ODF packages, namespace aliases, styles
and inheritance cycles, explicit whitespace counts, lists/tables, notes/bookmarks,
deferred pictures and malformed/resource limits. The sample generator writes
ODT mimetype first and uncompressed; only known generated outputs are replaced.
No office installation or converter is required.

The reader.rtf test uses original text/binary fixtures and exercises Unicode
fallback/surrogates, code pages and font selection, scoped formatting,
bookmarks/notes, hex/binary rasters, ignored destinations and malformed/limit
cases. No office application or external converter is used. The developer sample
generator also accepts --format rtf, and all writes all three office samples.
--help still runs before image reads or output creation; exit codes remain0/1/2.

### CB7 regression coverage

`reader.seven_zip` exercises original Copy/LZMA/LZMA2-solid archives, compressed
headers, independent/concurrent cursors, UTF-8 names, CRC32 including zero,
malformed/protected/unsupported inputs, typed memory/work/page/index limits and
cancellation. `reader.cli` checks content detection under misleading extensions;
`tests/comic_smoke.py` also decodes/navigates the original `samples/comic-demo.cb7`
and restores its page/zoom through the owned terminal harness. Neither suite
requires an installed 7-Zip or XZ command. The 7zip budget generation fails at
configure time if a pinned source anchor disappears or becomes ambiguous.

`reader.recent` checks bounded MRU XML, canonical Unicode path deduplication,
capacity/byte eviction, malformed data, missing books and atomic replacement
failure. `python tests/navigation_smoke.py --help` describes owned ConPTY/PTY
checks for full-row selection colors, inactive focus, F2, compact layouts,
recent-open/restart/missing-file recovery and `--no-state`. It creates only its
private evidence/state directory and child processes, with no desktop windows.

## Native PDF library

[Reader PDF core](../libs/pdf/README.md) builds independently with C++23.
In Reader, run `ctest --test-dir BUILD -R reader.pdf --output-on-failure`
to check the core, Reader adapter, comparison tool and default engine.
The full application still links the PDFium runtime. The Reader adapter builds
a pinned static OpenJPEG codec for explicitly declared 8-bit JPEG 2000 samples.
The standalone library accepts synchronous callbacks for inflation and image
decoding. See the [dependency assessment](security-dependencies.md) and
[engine limits](formats.md#pdf-fixed-pages).

## PDFium runtime

The pinned PDFium package currently supports Windows x64 and Linux x64, including
the supported WSL2 configuration. `cmake/Pdfium.cmake` selects the exact
chromium/8244 archive and SHA-256 for each platform; it never discovers a system
PDFium copy. The selected build has no V8/JavaScript or XFA support. This CMake
project compiles Reader locally but consumes an upstream prebuilt PDFium runtime;
it does not locally reproduce PDFium's native build.

Runnable targets need `pdfium.dll` on Windows or `libpdfium.so` on Linux beside the
executable. The CMake runtime-copy helper places the selected library next to
Reader and the focused PDF test. Linux consumers use an executable-relative
`$ORIGIN` runtime search path. Copy the matching library when moving a build;
a standalone `reader.exe` or `reader` file is not the whole PDF-enabled package.
Retain the complete [third-party notices](../THIRD_PARTY_NOTICES.md), including
the selected PDFium dependency notices and FreeType's FTL terms. FreeType's GPL
alternative is not the option selected for this distribution. The selected native
components and their notices are separate from operating-system/toolchain runtime
terms; an inventory of Reader dependencies is not a claim about every binary on
the host system.

The original `samples/format-original.pdf` contains three pages, Helvetica text,
vector shapes, a title and authored bookmarks whose order differs from page
order. `reader --inspect samples/format-original.pdf` reports the title, page and
contents counts and selected raster DPI without rendering pixels.

`reader.pdf` exercises original native PDFs: geometry/title/outline, RGB rendering,
pre-allocation admission, input/pixel/metadata limits, cancellation, malformed and
protected inputs, concurrent callers and source changes. `reader.page_model`
includes an unencoded native raster provider and verifies worker-only rendering,
exactly-once admission, cached/external pixel owners, rejected reservations before
allocation, malformed provider results and superseded intent. Keep a PDF runtime
beside any separately copied focused-test executable.

Qualify Windows and WSL2 Debug/Release builds and owned terminal interactions:
PDF to/from reflow books, fit-width tall-page scrolling, outline/page activation,
F2/F9, resize, hidden images, changed DPI, positions and orderly close during page
work. Protocol captures can prove selected bytes and state; they do not substitute
for physical terminal visual acceptance. Native parser scratch has no total RSS
cap, and cancellation remains cooperative at the documented source boundaries.

`python tests/chm_smoke.py --help` describes the hidden Windows ConPTY/Linux PTY
CHM check. It requires an executable and a new evidence directory; Windows can
use `--conpty-dll` with an existing modern ConPTY runtime. The script uses the
original CHM sample to exercise chapter links, SIXEL, notes, search, authored
contents, resize and position/recent restart. It writes only private state and
snapshots below the requested directory, exits 0 for pass/help, 1 for a failed
check, and 2 for invalid arguments; it opens no GUI windows or user profiles.
Transport checks do not establish physical pixel appearance.

## Shared syntax annotations

`reader.syntax-annotations` exercises the shared result adapter: all Reader
roles, owning region snapshots, content/region qualification, Unicode/CRLF,
NBSP transcripts, cancellation and admission limits. `reader.syntax` retains the
full language/authored-policy corpus. Both use the installed Portals core target.
The package configure probe rejects an SDK whose common annotation headers and
linkable publication API do not match Reader's requirements.
`reader.syntax-unavailable` injects only an unavailable upstream factory; it
checks a typed failure and retained authored plain presentation through the real
annotation/model implementation.

The [annotation contract and adapter reference](text-annotations.md) describes
source coordinates, authored span fragments and synchronous Lexilla limitations.
Portals' shared-model/scanner tests cover the common publication and storage
protocol; Reader tests do not establish editable TextArea rendering or physical
terminal speed.

See the [CI and release guide](releasing.md) for workflow triggers, qualified SDK configurations, release artifacts and publication.

## CI console runtime

`python tools/ci/fetch_conpty.py OUTPUT [--archive FILE]` prepares Microsoft's
pinned x64 ConPTY test runtime. It verifies the complete package and both runtime
files, creates a new output directory and writes a provenance receipt. The parent
of OUTPUT must exist. Without `--archive` it downloads the official NuGet package;
`--help` is available without input or side effects. Exit codes: 0 success/help,
1 I/O or verification error, 2 invalid arguments. It never installs system files
or changes console settings. `python tools/ci/test_fetch_conpty.py` runs its
small offline fixture suite.

Windows CI passes the resulting `conpty.dll` through each smoke tool's
`--conpty-dll` option; `OpenConsole.exe` stays beside it. The runtime is a test
input and is not included in Reader release packages. Linux CI explicitly uses
GCC 14, matching the published SDK's toolchain; runtime compatibility still needs
the native release checks.

## Bounded raw-text backend

`reader/text_file.hpp` provides a cold `TextFileSource` owner over the SDK's
`FileDocumentProvider` and `ByteDocumentSource`. It reuses the caller's aggregate
`SourceBudget`; source inspection, reads, decoding and search belong on the
existing background executor. The descriptor contains no whole-file text copy.
The defining decoder contract includes `DocumentDecoderOptions::rejectNul`;
configure against the matching SDK rather than an older package missing that member.

`boundedTextFileFormat` classifies recognized source filenames at any size and
`.txt`/`.text` above a configurable eager threshold (64 MiB by default), using a
bounded 4 KiB signature probe. `largeTextFileFormat` retains its threshold for
both kinds; the TXT-only `isLargeTextFile` helper retains its suffix behavior. Generic/broken strong ZIP headers are vetoed before
role classification. Containers remain on their existing size-limited loaders.
The UI owns only metadata plus the cold backend, and uses the native bounded
DocumentView/findBar. EPUB, Office and other container streaming is not implied.

The initial projection preserves physical lines (AUTO/literal). Explicit reflow
and codecs outside UTF-8/16/32 or Windows-1251/1252 fail with a typed diagnostic.
AUTO retains a provisional BOM/UTF-8 projection policy, even when a byte seek reaches
EOF. Only a proven uninterrupted scan from origin through EOF at one sealed source
revision could establish complete validity; this backend does not perform that scan.
Malformed input and decoded NUL are rejected in the viewed window. Original byte
offsets stay 64-bit. ReadingPosition::sourceByteOffset uses XML version 4 and
`source_byte`, mutually exclusive with paragraph-relative canonical UTF-8
`textByteOffset` and page IDs. Bounded positions use a separate format/encoding
profile; eager XML versions 1–3 remain readable. Exact total line counts are optional.

The focused `reader.text_file` CTest covers a deterministic 5 GiB logical valid-text
provider, a generated valid TXT above 64 MiB, bounded window reads, cold/UI affinity,
shared-root pressure, cancellation, retained-page ownership, source changes and the
strict decoded-NUL policy. It creates and removes only its private temporary
fixtures. SourceBudget observations measure admitted SDK storage, not process RSS.


### Standing real-book formatting reference

Use the Arthur Rackham illustrated edition of Lewis Carroll's *Alice's Adventures
in Wonderland*, [Project Gutenberg 28885](https://www.gutenberg.org/ebooks/28885),
as the standing real-book example for relevant formatting changes. The qualified
EPUB has SHA-256
`8fc0e5991b8d9b94d70c06026d804e80852e766554ca162bd4fbba2dc093b605`
and size 1,475,470 bytes. This pins the existing reference copy; future downloads
may have different packaging. The book binary is not stored in this repository.

For touched behavior, check ordinary prose/dialogue, paragraph indentation and
spacing, inline emphasis/links, illustration order and continuation during
scrolling, one/two-page layouts, narrow fallback and light/dark themes. These are
focused examples, not a requirement to reread the entire book or repeat an
unrelated build matrix. Record the exact executable and evidence provenance.

The mouse-tail poem is a diagnostic example of explicit line breaks, inline span
margins and changing font sizes (`div.poem` in chapter 3). The current terminal
paragraph subset does not reproduce its full shape or variable typography; a
complete graphical rendering is deferred beyond the current release. Preserve
its textual content and existing line-break behavior. User-provided expected
images must be distinguished from actual Reader output. See the supported
[paragraph CSS subset](formats.md) before claiming formatting fidelity.


Проверка режимов Markdown и сведений о файле:
`python tests/markdown_source_smoke.py --help` доступна без сборки и записи файлов.
Рабочий запуск требует `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`;
`--scenario basic|large|all` выбирает обычные проверки, большой файл либо оба
набора. В Windows `--conpty-dll FILE` выбирает существующую среду ConPTY.
Создаются собственные фикстуры, состояние и транспортные свидетельства;
закрываются только собственные процессы. Пользовательский буфер обмена не
изменяется. Коды: 0 — успех/справка, 1 — ошибка проверки, запуска или I/O,
2 — ошибка параметров. Транспортная реконструкция не подтверждает физические
пиксели терминала.

Проверка настроек просмотра: `python tests/source_view_options_smoke.py --help` не требует сборки и не создаёт файлы. Рабочий запуск требует `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; в Windows можно указать `--conpty-dll FILE`. Проверяются ширина Source, номера строк и маркер фокуса в светлой и тёмной темах. Создаются собственные фикстуры, состояние и VT/JSON-свидетельства; закрываются только собственные процессы, буфер обмена не меняется. Коды: 0 — успех/справка, 1 — ошибка, 2 — неверные параметры. Транспортные данные не подтверждают физические пиксели терминала.

`source_view_options_smoke.py --theme both|light|dark` limits the palette scope (default: both).
Для адресной проверки палитры используйте `--theme both|light|dark` (по умолчанию обе).

Проверка режимов ширины: `python tests/width_modes_smoke.py --help` доступна без сборки и записи файлов. Рабочий запуск требует `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; `--theme both|light|dark` выбирает палитры (по умолчанию обе), `--conpty-dll FILE` — среду ConPTY в Windows. Создаются собственные фикстуры, состояние и VT/JSON-свидетельства; закрываются только собственные процессы, буфер обмена не меняется. Коды: 0 — успех/справка, 1 — ошибка, 2 — неверные параметры. Транспортные данные не подтверждают физические пиксели терминала.

В Windows тест `python tests/http_windows_loopback.py --client BUILD/reader_http_windows_client.exe`
проверяет Schannel на локальном сервере. Параметры `--openssl FILE` и
`--evidence-dir NEW_DIRECTORY` выбирают OpenSSL вместо поиска в PATH и включают
запись отчётов. Клиент `reader_http_windows_client MODE URL` использует локальный
HTTPS с тайм-аутами 5 и 2 секунды. Только при явном выборе `--public-get` или
`--public-header-limit` он обращается к указанному адресу HTTPS с путём
`/robots.txt`. Системное хранилище не меняется. Справка `--help` работает без
входных данных. Коды 0, 1 и 2 означают успех, ошибку проверки и ошибку аргументов.

Проверка TLS для Linux запускается командой
`python tests/http_tls_loopback.py --client BUILD/reader_http_tls_client`.
Для тестовых сертификатов нужен OpenSSL из PATH или `--openssl FILE`.
Параметр `--evidence-dir NEW_DIRECTORY` сохраняет отчёты, `--skip-system-ca`
предназначен для проверки адаптера за пределами Linux. Клиент
`reader_http_tls_client MODE HOST PORT CA_FILE` обращается только к локальному
серверу. Общий тайм-аут по умолчанию составляет 10 секунд, на соединение
отводится 5 секунд. Тест удаляет временные ключи и не меняет хранилище
сертификатов. Обе команды поддерживают `--help` без входных данных.
Код 0 означает успех или справку, 1 — ошибку проверки, 2 — неверные аргументы.

Клавиатурная проверка ширины: `python tests/width_keyboard_smoke.py --help` доступна без сборки и записи файлов. Для запуска нужны `--exe BUILD/reader[.exe] --evidence-dir NEW_DIRECTORY`; необязательные `--theme both|light|dark` (по умолчанию обе) и `--conpty-dll FILE` выбирают палитру и среду ConPTY. Проверяются сочетания клавиш и фокус настроек при широкой и узкой раскладке. Создаются частные фикстуры, состояние и VT/JSON-свидетельства; закрываются только собственные процессы, буфер обмена не меняется. Коды: 0 — успех/справка, 1 — ошибка, 2 — неверные параметры. Транспортные данные не подтверждают физические пиксели.

## Optional native Markdown graphics

`READER_ENABLE_NATIVE_MATH`, `READER_ENABLE_NATIVE_DIAGRAMS` and
`READER_ENABLE_NATIVE_PLOTS` are independent
CMake options, all OFF by default. Enabled engines are static C++23 targets
`reader_math`, `reader_diagrams` and `reader_plots`; they do not depend on Reader UI
or Markdown. Their [math](../libs/math/README.md), [diagram](../libs/diagrams/README.md)
and [plot](../libs/plots/README.md) guides describe the bounded APIs.

An enabled engine requires the optional `portals::drawing` target. Supply an
installed Portals SDK with drawing enabled, or a matching `PortalsDrawing`
package through `CMAKE_PREFIX_PATH`. A development SOURCE provider builds the
component when Portals is configured with `PORTALS_ENABLE_DRAWING=ON`. The
Portals 0.14.1 is the target SDK for Reader 0.7.3. It includes this drawing
target and its required notices.

```powershell
cmake --preset windows-release -DPortals_DIR=C:/sdk/portals/lib/cmake/Portals -DPortalsDrawing_DIR=C:/sdk/drawing/lib/cmake/PortalsDrawing -DREADER_ENABLE_NATIVE_MATH=ON -DREADER_ENABLE_NATIVE_DIAGRAMS=ON -DREADER_ENABLE_NATIVE_PLOTS=ON
cmake --build --preset windows-release --target reader reader_portals_document_tests reader_math_component_tests reader_diagrams_component_tests -j 2
ctest --preset windows-release -R 'reader\.(portals_document|math_component|diagrams_component)$'
```

With both options OFF, no engine, drawing implementation, embedded font or engine
test target enters Reader's build graph. The canonical Markdown blocks remain
available as code text. The adapter prepares only demanded blocks on a worker;
scene/text/font owners and raster outputs share the document's SourceBudget.
There is no intermediate image encoding and no separate persistent pixel cache.
RasterContext capacity rejections preserve a retryable failure rather than
switching to text mid-revision. Its existing error contract does not distinguish
shared-pressure rejection from custom per-domain hard caps; consumers must supply
a domain large enough for their configured generated-image extent.

The focused transport check is:

    python tests/native_graphics_smoke.py --help

With both native features built, it checks actual emitted SIXEL for wide/narrow
light/dark output, resize, source round trips and unsupported-text fallback.
It decodes captured rasters without synthesizing the formula or chain. Synthetic
terminal capability replies do not establish physical terminal fidelity.

The diagram engine exposes a bounded Mermaid frontend and shares its native
chain layout with the low-level chain API. Reader recognizes the mermaid fence;
unsupported Mermaid grammar is kept as source. This is syntax interoperability,
not an embedded Mermaid runtime.


This integration requires a coherent Portals SDK with the SIXEL palette API and
per-command `RasterCommand::transparent_color` support, including its propagation
through mixed image blocks. Reader 0.7.3 targets Portals 0.14.1, which includes
this API. This source-compatible API addition still requires rebuilding the SDK
and its consumers together; do not configure this revision against the older
0.12.0 package.

The renderer owns one fixed palette for all Reader themes, including resolved
terminal colors. Reserved theme anchors avoid the blue background introduced by
RGB332 quantization. SIXEL expresses palette components as integer percentages,
so an anchored color can still differ by about one 8-bit channel unit. Native
blocks therefore key out their exact source background before palette conversion;
terminal text cells provide the original page RGB. Other pixel colors keep the
normal fixed-palette approximation, and ordinary illustrations have no key.
Reader uses conservative cell-row cleanup before graphics updates. Keyed blocks
knock out to terminal cells, not to an image underneath; this is not alpha compositing.
Theme changes reuse the palette; replacing it requires repainting retained graphics.
Preparation work is derived from the actual anchor count and encoding passes;
this does not raise image memory limits.

Run `reader_portals_host_tests --raster-profile` for the focused native palette
and large-image work-budget regression, without the unrelated host checks.
`--help` needs no input files or terminal and performs no checks. Exit codes are
0 for success/help, 1 for a failed check, and 2 for invalid arguments. The focused
mode uses in-memory fixtures and does not start UI processes or write files.

`native_graphics_smoke.py --scenario rendering|navigation|palette|fractions|prescripts|integrals|plots|sine|expressions|plot-math|background|all` selects
transport checks (default: all); `--theme both|dark|light` scopes the rendering
cases. The palette case cycles all built-in themes and resolved AUTO in one
session, checks decoded backgrounds against actual text cells and verifies that
palette registers stay fixed. Evidence includes original VT output and decoded
rasters; this remains separate from physical terminal qualification.


`reader_portals_host_tests --markdown-progress FILE` checks a local Markdown
fixture through the real host model: PageDown to the end, Home and End. It uses
bounded worker turns and pages, reads FILE and its local image resources, and
opens no UI windows or persistent reading state. The report-sized fixture is
supplied explicitly; the default host suite is unchanged. Exit codes are 0 for
success/help and 1 for setup, arguments or failed assertions. Use `--help`
without inputs to see all selectors.

The progress fixture must end with a text paragraph whose final UTF-8 suffix is
unique. Completion is checked against visible accepted text; the transport EOF
flag is not the acceptance condition. The regular AUTO syntax mode is enabled.
`--reading-navigation` runs only the existing page-geometry, two-column and
pending-theme checks using owned temporary fixtures. It has no arguments or UI
windows, removes its own temporary data, and uses the same exit codes as above.


`reader_portals_host_tests --link-addresses` checks retained web/relative/internal
addresses, readonly navigation, Escape and position preservation with owned
fixtures. It opens no browser, writes no clipboard data and creates no persistent
reading state. Exit codes are 0 for success/help and 1 for setup or assertion
failure; `--help` requires no fixture and performs no checks.

The `fractions` scenario reads the checked-in `samples/math-fractions.md`, copies
it unchanged into the owned evidence directory, and checks fraction/index SIXEL
output in light/dark themes at 112 and 32 columns. It includes source round trips,
Home/End navigation, resize restoration and unsupported integral fallback.
Use the existing `--exe`, `--evidence-dir` and optional `--conpty-dll` arguments.
No renderer process or JavaScript runtime is involved.

The `prescripts` scenario uses `samples/math-prescripts.md` through the same
math-sample harness: four labeled corners, carbon-14 and omitted left indices.
It verifies the three generated rasters, both themes, 32/112-column resize,
source round trips, Home/End, unsupported-command fallback and unchanged source.

The `integrals` scenario checks `samples/math-integrals.md` with the same
math-sample harness and 32/112-column light/dark checks. The native math engine
constructs integral/infinity contours with fixed segment counts through the
existing Drawing API; no extra font, renderer process or runtime is loaded.
The component tests retain the existing scene command cap and check its
exhaustion, limits, font sizes, source ownership and bound-order equivalence.

The optional `reader_plots` library exposes `preparePlot(span<Point>, Bounds,
Font, SourceBudget, Options)` for reusable sampled-data scenes. Its function
frontend is independent of the generic renderer; `parsePlot` accepts the
reciprocal quadratic or sine and finite interval, and `prepareFunctionPlot` samples it.

Enable it with `-DREADER_ENABLE_NATIVE_PLOTS=ON`; build
`reader_plots_component_tests` for point/geometry/admission/lifetime checks.
`reader_portals_document_tests --native-graphics` selects the related provider
checks; `--help` prints usage without creating sources or running tests.
`native_graphics_smoke.py --scenario plots` checks the actual mixed example
in narrow/wide light/dark terminals, including source and resize.
The scenario requires both native math and native plots in the supplied exe.

A plot derives finite command capacity from admitted pixel width, point count
and bounded ticks. The temporary sample/tick buffers and immutable scene share
the document budget. This does not change the math renderer's command limit.

When math and plots are enabled together, `reader_plot_math` composes mathematical
titles without adding math dependencies to the generic plot target. Build
`reader_plot_math_component_tests` for composition, ownership and pressure checks.
`native_graphics_smoke.py --scenario plot-math` selects just the reciprocal and
sine examples, with both themes, 32/112-column resize, source and scroll checks.

`reader_expression` is a fixed-capacity, UI-independent C++ expression compiler
and evaluator. `reader_expression_tests` covers grammar, numeric
results, domain and interval-continuity rejection. The plot tests separately
check that `breakBefore` suppresses both line and fill. The focused `plot-math`
transport scenario also includes the checked-in expression/pole example.

`python tests/ui_observer_contract_tests.py` checks color observation across
resize, synchronized-frame completion, single-click coordinates, strict palette
failures and input trace persistence without an executable, network or UI child.
`--help` uses unittest help without running checks. The UI harness retains
`input-trace.jsonl` beside its owned VT and snapshots; text/color captures share
one immutable observation, and palette waits retain their matched frame.

`native_graphics_smoke.py --scenario background` selects a focused regression on
`samples/integral-area.md`: light/dark and resolved AUTO, 112-to-32-column resize,
line scrolling with partially clipped graphics, Home and width restoration.
It decodes freshly emitted SIXEL after each action and requires transparent
pixels inside the actual graphic content, instead of accepting a color tolerance
for opaque background rectangles. Its synthetic 10x20 cell geometry, color replies
and transport observations do not constitute physical terminal qualification.
`python tests/native_graphics_contract_tests.py` checks the decoder's transparent
holes and the sample's End/Home position predicates without launching Reader.


### Reference-terminal framebuffer verification

`python tests/virtual_terminal_pixels.py --help` describes replay of retained Release
VT in real xterm/Xvfb, without rebuilding or launching Reader. See the
[English](virtual-terminal.md) and [Russian](virtual-terminal.ru.md) instructions
for prerequisites, identity checks, outputs, exit codes and host limitations.
`python tests/test_virtual_terminal_pixels.py` checks the harness offline.

## Graphic font checks

`python tests/graphic_fonts_smoke.py --help` describes the focused persistent-font UI check.
Use `--exe` and a new `--evidence-dir` to verify independent formula/label faces, restart,
light/dark themes and narrow resize in owned terminals. It retains VT/SIXEL observations,
not physical terminal pixel proof. See [graphic fonts](graphic-fonts.md)
and the [Russian guide](graphic-fonts.ru.md).

## Native graphics qualification

The [qualification matrix](native-graphics-testing.md) and its
[Russian version](native-graphics-testing.ru.md) describe the existing
component targets, mixed Reader fixture, evidence and coverage limits.

### File relinking check

`python tests/relink_ui_smoke.py --help` describes a focused existing-binary check:
48/32 columns, both palettes, local and acquired books, explicit file relinking,
saved positions and unchanged OPDS provenance. It uses original fixtures, an
owned loopback provider and isolated state; no user books or public catalogues.
It records actual terminal output, cell/color snapshots and input traces. These
are VT reconstructions, not physical terminal pixel screenshots. The helper
performs no build; `--help` creates no fixtures and needs no inputs. Exit codes
are 0 for success/help, 1 for a failed check/I/O/runtime error and 2 for arguments.
See [the user guide](usage.md#find-a-moved-book) and
[the Russian guide](usage.ru.md#найти-перемещённую-книгу).

### Same-volume book-operation check

`python tests/relocation_ui_smoke.py --help` documents the focused existing-binary
Rename/Move check. It creates original books and isolated state, verifies both
palettes at 32/48 columns, local/OPDS identity, exact saved marks, cancel/conflict,
restart and zero repeated network acquisition. Evidence includes actual VT,
cell/color snapshots and input traces; it performs no build. `--help` creates no
files or processes; exit 0 success/help, 1 check/runtime/I/O error, 2 arguments.
See [the user guide](usage.md#rename-and-move-library-books) and
[the Russian guide](usage.ru.md#переименование-и-перемещение-библиотечных-книг).

`reader_library_tests` also checks interrupted-journal recovery, no-replace races,
native identity, sharing failures, case-only renames and schema migration. The
optional `READER_MOVE_OTHER_VOLUME_ROOT` points to an explicitly owned fixture
parent on a different filesystem volume; tests report cross-volume rejection as
unverified if it is absent or resolves to the source volume. The variable never
names a user library and is used only by this test executable.

### Cross-volume book-operation check

`python tests/cross_volume_ui_smoke.py --help` documents the focused existing-binary
Windows Move check. `--other-volume-root` must name a new owned fixture directory
on a different volume from `--evidence-dir`. It verifies local/OPDS books in both
palettes at 32/48 columns, bytes, identity, saved positions, restart and no repeat
acquisition. Markdown checks retain source codec and exact reading return.
The script records real VT/cell/input evidence, never builds and never accesses
user books. `--help` needs no inputs and creates no files or processes. Exit 0
success/help, 1 check/I/O/runtime error, 2 invalid arguments. Ordinary stop/recovery
and copy failure cases are covered by the focused native catalogue tests.

### Named bookmark checks

`reader_bookmark_tests` (`reader.bookmarks`) checks bounded CRUD, stable IDs,
UTF-8/XML errors, atomic failure, leases, alias conflicts and managed relocation.
`reader_portals_host_tests --bookmarks` checks accepted logical positions and
representation transitions without windows. `reader_keymap_tests` checks defaults
and nonrepeating commands across the three profiles.

`python tests/bookmarks_smoke.py --help` documents the existing-binary terminal
check. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIR`; optional Windows
`--conpty-dll FILE` chooses an installed runtime. `--scenario crud|relocation|all`
and `--profile dark-48|dark-32|light-48|light-32` isolate a related scenario/profile.
It creates only original FB2 fixtures, private state and a loopback OPDS server,
then records actual VT, input traces and text/color JSON. Checks keyboard CRUD,
restart, resize and local/downloaded book rename/move with stable catalogue and
bookmark identities. Only owned hidden children are closed. No builds or external
catalogues; captures reconstruct terminal cells, not physical pixels or FPS.
Exit 0 pass/help, 1 runtime/check/I/O failure, 2 bad arguments. Help needs no inputs,
creates no files and starts no processes.

### Shared native dialog appearance checks

`tests/dialog_appearance_smoke.py` checks the existing Reader binary
through owned Windows ConPTY or Linux PTY. Use `--exe BUILD/reader[.exe]
--evidence-dir NEW_DIR`; optional Windows `--conpty-dll FILE` selects an installed
runtime. `--scenario basic|remaining|library|all|sizing` separates Document info/Open book/Settings
from the remaining native dialogs; `--profile dark-48|dark-32|light-48|light-32`
selects one profile without repeating already verified profiles. The separate
`sizing` scenario uses `--profile dark-80|light-80` (both by default), audits all
eight modal kinds and checks bookmark/document-info width, selection, drafts and
readonly paths through 80x25, 160-column and 32-column viewports. Original local
FB2/Markdown, temporary library/state, raw VT/input and cell/color JSON stay in the
new output directory. Checks rounded bracketed frame captions without a duplicate
heading row, editor/readonly behavior, resize, cancellation and shared shadows.
No external resources, clipboard copies, builds or user state/books. Only owned
hidden children are closed. Cell replays do not establish physical pixels/FPS.
Exit 0 pass/help, 1 check/runtime/I/O failure, 2 invalid arguments. Help requires
no executable, starts no process and creates no files.

RU: `python tests/dialog_appearance_smoke.py --help` проверяет нативные диалоги
готовой сборки на собственных FB2/Markdown и отдельном состоянии. Параметры
`--scenario` и `--profile` позволяют не повторять уже проверенные сценарии.
Сценарий `sizing` проверяет размеры диалогов при 80×25, 160 и 32 колонках;
для него доступны профили `dark-80` и `light-80`.
Результаты — VT, трасса ввода, текст/цвета JSON и сводка; это реконструкция ячеек,
а не проверка физических пикселей. Справка работает без входных данных и процессов.

### Grouped Settings check

`python tests/settings_panel_smoke.py --help` describes the existing-binary
Settings check. Use `--exe BUILD/reader[.exe] --evidence-dir NEW_DIR` and, on
Windows, optionally `--conpty-dll FILE`. `--profile dark32|dark48|light32|light48`
selects a palette/width; repeat `--case structure|navigation|values|resize|resume`
to limit the run to related scenarios. The default checks all profiles/cases.
Original Markdown and isolated state stay in the new evidence directory, with
raw VT, input traces and immutable cell/color observations. It checks group
spacing, same-row values, keyboard focus, inline/persistent choices, resize and
restart. It does not build, contact catalogues or access user documents/state.
Only owned hidden child processes are closed. Cell replays do not establish
physical font pixels or performance. Exit 0 means pass/help, 1 check/runtime/I/O
failure and 2 invalid arguments. `--help` and `--self-test` need no paths, create
no files and start no processes; the latter checks deterministic parser contracts
without claiming runtime UI coverage. See [Settings](settings-panel.md).

RU: `python tests/settings_panel_smoke.py --help` описывает проверку готового
Reader: группы и значения, стрелки и Tab, сохранение выбора, resize и перезапуск.
`--profile` и повторяемый `--case` ограничивают проверку связанными сценариями.
Новые собственные данные и VT/JSON/трасса ввода сохраняются в `--evidence-dir`.
Сборки, сеть, пользовательские книги и состояние не затрагиваются. Это проверка
терминальных ячеек, не физических пикселей. `--help` и `--self-test` работают
без путей, файлов и дочерних процессов; `--self-test` проверяет парсер, выбор пункта меню и ожидание движения фокуса.
Коды: 0 — успех/справка, 1 — ошибка проверки/выполнения/ввода-вывода, 2 — аргументы.

### Fixed 0.10.0 recovery contracts

`tools/ci/recovery_0100.py` is an internal library used by the fixed Debug recovery
workflow to validate producer metadata, retained qualification, allowed paths and
Ninja link-pool edges.
It performs no downloads, builds or Reader launches. Run
`python tools/ci/test_recovery_0100.py` for positive/negative contracts; `--help`
shows the unittest runner help without running tests. See [release recovery](releasing.md).


Optional chemistry: `READER_ENABLE_NATIVE_CHEMISTRY=ON`; see the [component and focused checks](chemistry.md).

## Workflow supply chain

[Security tools](../tools/security/README.md) provide the local workflow policy checker,
read-only repository protection report and offline tests. All tools expose --help.
See [SECURITY.md](../SECURITY.md) for private reporting and release attestations.

Use the [dependency inventory](security-dependencies.md) to check pinned identities, produce a CycloneDX SBOM and query OSV.
See [static analysis](static-analysis.md) and [runtime sanitizers](sanitizers.md) for coverage and CI limits.
