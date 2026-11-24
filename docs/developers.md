# Developer guide

## Native build

Use a Visual Studio Developer PowerShell configured for the installed C++ toolset. Required tools are a compiler with C++23 support, Ninja, and CMake supporting preset schema 6. No machine-specific Visual Studio installation path is part of the project commands.

```powershell
cmake --preset windows-debug
cmake --build --preset windows-debug
ctest --preset windows-debug

cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release
```

Presets place outputs in `build/windows-debug` and `build/windows-release`. Use a separate build directory for other compilers or incompatible options. Do not reuse a build directory with a different generator or toolset.

CMake FetchContent downloads pinned archives and verifies their hashes. The dependency declarations are in `cmake/Dependencies.cmake`; libmobi integration is in `cmake/Mobi.cmake`. Local source overrides can use CMake's `FETCHCONTENT_SOURCE_DIR_<NAME>` cache variables, but an override changes the source actually tested and must be recorded with verification results. Runtime book loading needs no network or Python installation.

## Checks

CTest is the entry point for focused native tests. Keep checks appropriate to the changed contract:

| Area | Required observations |
| --- | --- |
| Formats | Successful loads with pictures, source-order/contents/notes assertions, malformed/DRM inputs and resource bounds. |
| Layout | Grapheme boundaries, display-cell width, paragraph alignment, image geometry, limits and logical reflow anchors. |
| Images | Valid/invalid encoded data, dimension limits, scaling/cropping and bounded SIXEL output. |
| Terminal adapter | Owning frame lifetime, clipping, clearing old raster cells, partial output accounting, replacement, drain and close. |
| CLI and state | Help without a book, argument errors, inspect without interactive UI, state identity/invalidation and explicit preference overrides. |

A headless terminal test can establish protocol bytes and ownership behavior. Synthetic scroll fixtures that reduce 24 covered cells to 6 measure cleared terminal cells, not frame rate or physical display performance. It does not establish how a physical Windows Terminal session renders those bytes. In the intended terminal, check mixed text/pictures, scrolling to and through pictures, resize, focus traversal, the responsive Commands catalog, path-field opening, contents/note jumps, back navigation, exit and restored terminal modes. Changing font geometry requires another session query or explicit cell-size override.

The implementation targets native Windows Terminal; compact layouts are tested in Windows terminal-cell geometries. This does not establish support for Termux or another terminal platform. Synchronized output uses the [Windows Terminal synchronized-output sequence](https://learn.microsoft.com/en-us/windows/console/console-virtual-terminal-sequences#synchronized-output).

## API documentation

Install Doxygen, then configure with documentation enabled:

```powershell
cmake --preset windows-debug -DREADER_BUILD_DOCS=ON
cmake --build --preset windows-debug --target reader_docs
```

Open `build/windows-debug/docs/html/index.html`. The Doxygen template is `docs/Doxyfile.in`; it includes public headers and these Markdown guides. Review warnings and generated pages when changing a public interface. An installed Doxygen executable and a configured target are prerequisites; a template alone is not a successful documentation build.

## Dependency changes and distribution

Keep version pins and archive hashes together. A dependency upgrade must recheck integration patches, resource behavior and relevant licenses. The libmobi integration verifies the exact normalized wrapper header before enabling ZIP declarations; an unexpected upstream file causes configure to fail instead of applying an unreviewed patch.

Reader currently links libmobi statically. Its LGPL obligations therefore matter when distributing an executable. Preserve the corresponding library source, local changes, build information and the material needed to relink the application with a modified compatible library, or use another compliant distribution arrangement. Full license texts and notices must accompany a distributable package. [Third-party notices](../THIRD_PARTY_NOTICES.md) identify source texts and the local miniz integration change; that inventory does not itself verify a packaged executable.

Keep local test evidence and machine-specific helper scripts outside user-facing documentation and release packages. Do not copy unrelated dependency examples or test books into a distribution without checking their separate terms.

## Developer tool catalog

| Program | Purpose and help |
| --- | --- |
| `reader --help` | End-user CLI, input formats, preferences, limits, exit statuses and local state side effects. |
| `reader --inspect BOOK` | Parse a local book and report document/navigation counts without opening a terminal session or writing reading state. |
| `python tests/native_smoke.py --help` | Windows-only headless ConPTY regression harness. Creates only its own child processes and test artifacts; no desktop window is opened. Python is a test dependency, not a Reader runtime dependency. |

The CTest-owned `tests/cli_tests.py` helper receives the built executable and sample directory from CMake. It returns nonzero for process-contract failures. Tests never use a user's actual reading-state directory.

