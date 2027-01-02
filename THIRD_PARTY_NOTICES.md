# Third-party notices

Reader uses an installed Portals SDK and the following pinned dependencies. The dependency archive URLs and SHA-256 checks are maintained in `cmake/Dependencies.cmake`. This inventory describes source licenses and the required distribution material; it does not assert that a binary package has already been assembled or checked.

## Reader source license

Original Reader code is Copyright (c) 2026 ttldtor and licensed under BSL-1.0; the complete text is [LICENSE.txt](LICENSE.txt). This does not replace the licenses or copyright notices of dependencies, generated upstream data or adapted MOBI portions. Adapted source files identify the combined BSL-1.0 AND MIT conditions and preserve John Factotum's original 2022 notice. Full notices below remain part of source/distribution material.

## Direct dependencies

| Component | Pinned revision | License and original text | Distribution copy |
| --- | --- | --- | --- |
| Portals | Installed SDK; record the selected revision with build provenance | Boost Software License 1.0, [distribution license](licenses/portals-LICENSE.txt) | `licenses/portals-LICENSE.txt` |
| pugixml | `ee86beb30e4973f5feffe3ce63bfa4fbadf72f38` | MIT, [LICENSE.md](https://github.com/zeux/pugixml/blob/ee86beb30e4973f5feffe3ce63bfa4fbadf72f38/LICENSE.md) | `licenses/pugixml-LICENSE.md` |
| Lexbor | 2.7.0 (`de30a79397f8db1c22bce2fd5a792d84fd065762`) | Apache 2.0, [LICENSE](https://github.com/lexbor/lexbor/blob/de30a79397f8db1c22bce2fd5a792d84fd065762/LICENSE) and [NOTICE](https://github.com/lexbor/lexbor/blob/de30a79397f8db1c22bce2fd5a792d84fd065762/NOTICE) | `licenses/lexbor-LICENSE`, `licenses/lexbor-NOTICE` |
| Unicode Character Database | [17.0.0](https://www.unicode.org/Public/17.0.0/ucd/) case folding and character categories for Markdown | [Unicode-3.0](https://www.unicode.org/license.txt) | `licenses/Unicode-LICENSE.txt` |
| libarchive | `v3.8.11` | BSD-2-Clause, retained BSD-3-Clause/public-domain portions; BLAKE2 uses its CC0 alternative. [COPYING](https://github.com/libarchive/libarchive/blob/v3.8.11/COPYING) | `licenses/libarchive-COPYING.txt`, `licenses/libarchive-NOTICES.txt` |
| liblzma | `v5.8.4` | BSD Zero Clause (0BSD), [COPYING](https://github.com/tukaani-project/xz/blob/v5.8.4/COPYING) | `licenses/liblzma-COPYING.txt`, `licenses/liblzma-COPYING.0BSD.txt` |
| OpenJPEG (native PDF image codec) | [2.5.4 + 8314119](https://github.com/uclouvain/openjpeg/tree/8314119b067c0fc77834731168daaebd379fdb12) | [BSD-2-Clause](licenses/OpenJPEG-LICENSE.txt) | `licenses/OpenJPEG-LICENSE.txt` |
| miniz | `3.1.2` | MIT, [LICENSE](https://github.com/richgel999/miniz/blob/3.1.2/LICENSE) | `licenses/miniz-LICENSE` |
| stb_image | `6b5799bae8a1fe3792691ef4b72ae26434c3e799` | MIT or public-domain alternative; Reader uses the MIT option. [LICENSE](https://github.com/nothings/stb/blob/6b5799bae8a1fe3792691ef4b72ae26434c3e799/LICENSE) | `licenses/stb-LICENSE` |

Portals supplies native UI/application facilities. pugixml reads XML, Lexbor parses HTML, miniz reads ZIP archives, and stb_image decodes raster images. Their names here identify actual dependencies and license holders.

## Native syntax highlighting

Lexilla at [`4f0cf899f01497e7f45ab4c5ffee1cdbf27f86b8`](https://github.com/ScintillaOrg/lexilla/tree/4f0cf899f01497e7f45ab4c5ffee1cdbf27f86b8)
supplies headless native lexers through the Portals SDK. The paired Scintilla interface headers are pinned
at [`c4f161912f4afff81b0697f52f78ad7f0620ac25`](https://github.com/mirror/scintilla/tree/c4f161912f4afff81b0697f52f78ad7f0620ac25).
Keyword/profile data derives from SciTE
[`d166c05a44a7177c2771805267345d37adc1211f`](https://github.com/mirror/scite/tree/d166c05a44a7177c2771805267345d37adc1211f).
The selected components use the permissive Scintilla license. Preserve the full
`licenses/lexilla-LICENSE.txt`, `licenses/scintilla-LICENSE.txt` and
`licenses/scite-LICENSE.txt` notices and [syntax attribution](src/syntax/NOTICE.md).
Reader uses the bounded syntax engine supplied by Portals; it does not build a
separate Lexilla library or IDocument bridge. No Scintilla editor UI or SciTE
executable is built or linked. The retained patch is historical distribution material.

## Native MOBI implementation

The native MOBI core adapts format handling from
[foliate-js `mobi.js`](https://github.com/johnfactotum/foliate-js/blob/78914aef4466eb960965702401634c2cb348e9b1/mobi.js),
pinned at `78914aef4466eb960965702401634c2cb348e9b1`, under MIT. Preserve
`libs/mobi/NOTICE.md` and the complete
`libs/mobi/licenses/foliate-js-LICENSE.txt` in source and binary distributions.
The standalone core install includes these notices. JavaScript, Node and a browser
are not runtime or build dependencies of the C++ core.

A small original KF8 test book was generated with a corrected, pinned MIT
`leotaku/mobi` writer. Its producer revision, original-writer negative sample,
correction and tool-only dependency notices are recorded in
`libs/mobi/tests/fixtures/generator`. The generated book contains original text
and pixels. Go and the writer are not dependencies of Reader or its parser.

## miniz source notices

The miniz `LICENSE` contains the project-level MIT text. Preserve the per-file MIT notices in the corresponding source as well: `miniz_zip.c` includes an additional copyright notice for Martin Raiber. A source or binary distribution must retain the applicable copyright notices and permission text.

## Components retained through Portals

Use the exact files from the pinned Portals source tree. In particular, copying only the first license paragraph can omit data licenses or an alternative's complete terms.

| Component | Original source-tree license | Distribution copy and scope |
| --- | --- | --- |
| utf8proc and Unicode data | `vendor/utf8proc/LICENSE.md`: MIT notices and a separate Unicode data notice | `licenses/utf8proc-LICENSE.md`; retain the entire file. utf8proc is built with the native core. |
| Textual palette values | `vendor/textual/LICENSE`: MIT, Copyright 2021 Will McGugan | `licenses/textual-LICENSE`; retain the full notice for reused palette data. |
| WHATWG Encoding data | `vendor/whatwg-encoding/LICENSE`: CC BY 4.0 for the work; BSD 3-Clause for portions incorporated into source code | `licenses/whatwg-encoding-LICENSE`; preserve the complete text and copyright statement. |
| Boost.PFR | `vendor/pfr/LICENSE_1_0.txt`: Boost Software License 1.0 | `licenses/pfr-LICENSE_1_0.txt` when distributing the corresponding headers/source. |
| Lyra | `vendor/lyra/LICENSE.txt`: Boost Software License 1.0 | `licenses/lyra-LICENSE.txt` when distributing the corresponding headers/source or using its CLI target. |
| Monocypher | `vendor/monocypher/LICENCE.md`: BSD 2-Clause or CC0 | `licenses/monocypher-LICENCE.md` when distributing the retained source or a build that uses it. The pinned Portals CMake adds its implementation on native Linux, not Windows. |

The Portals archive also contains optional/test/example components: zlib (`vendor/zlib/LICENSE`, zlib license), doctest (`vendor/doctest/LICENSE.txt`, MIT), and doxygen-awesome (`vendor/doxygen-awesome/LICENSE`, MIT). If these source directories or artifacts built from them are redistributed, preserve those complete license files too. Reader's native dependency configuration disables Portals examples, tests and documentation. The Portals WASM gallery has additional web-package notices in `examples/wasm_gallery/LICENSES.txt`; it is not part of Reader's native application.

The stb archive includes PngSuite test images with their own `tests/pngsuite/PngSuite.LICENSE`. Reader's original format fixtures do not reuse those images. Keep separate sample/fixture terms if redistributing upstream dependency samples.

## Native RAR decoding

libarchive is linked statically for RAR4/RAR5 page reads; Reader enables only
its RAR and 7zip readers at runtime. ZIP containers still use miniz. CMake disables
system codec discovery, crypto backends, iconv, XML/regex providers, command-line tools,
tests and installation in the dependency. No system unrar/7-Zip program is run
by Reader. In particular GPL/AGPL/LGPL decoder dependencies are not selected.
The upstream project summary and per-file notices above must accompany binary
redistribution. This selection does not alter Reader's BSL-1.0 license.

The RAR regression tests embed a 677-byte compressed solid-RAR5 fixture derived
from the pinned libarchive test corpus. Its source hash, limited filename/header
changes and complete BSD-2-Clause notice are retained beside the bytes in
`tests/comic_tests.cpp`; the compressed payload is unchanged. It exercises archive
reads, not image decoding. Reader's original pages and the user's real comic are
checked separately.

## Native 7z decoding

Only liblzma from pinned XZ Utils 5.8.4 is compiled, under 0BSD. Its command-line
tools, shell scripts, translations, documentation and tests are disabled; GNU
getopt is not compiled or linked. XZ's source archive also contains GPL/LGPL
components; those are not part of Reader's selected library or binary. This is a
component selection, not a claim that the entire upstream archive is permissive.
The decoder-only static library is bound directly, without finding a system
liblzma. Reader's generated libarchive 7zip source adds allocation/work hooks and
rejects codecs outside the admitted decoder path. The exact generation anchors
live in `cmake/LibarchiveSevenZip.cmake`; the upstream file is unchanged. Its BSD
copyright and permission text remain in the generated source and existing
`licenses/libarchive-NOTICES.txt`. Original CB7 examples contain Reader's own
images; the 7-Zip executable used to create fixtures is a test-production tool,
not a Reader dependency, and is never invoked by Reader or its tests.

## Native PDF rendering

PDFium 162.0.8244.0 is loaded from the exact Windows/Linux x64 release archives
pinned in `cmake/Pdfium.cmake`; Reader does not discover a system PDF library.
The [binary wrapper release](https://github.com/bblanchon/pdfium-binaries/releases/tag/chromium%2F8244)
uses PDFium revision `2be387ab2df44893ceeafda0a692c20c48bad941` and wrapper
revision `b7acff4fd5461dc9d3d44a2b77fcda48da2ebb92`. JavaScript and XFA are disabled.
Archive/runtime hashes, configuration and notice hashes are retained in
`licenses/pdfium-8244/manifest.json`. These upstream binaries were not locally reproduced.

Preserve the entire `licenses/pdfium-8244` directory beside binary distributions,
along with this notice and the other Reader dependency notices. It includes the
wrapper's MIT license, PDFium's BSD notice and complete dependency notices.
The retained bytes come from the Linux package; Windows notice contents differ
only in line endings, with both sets of hashes recorded in the manifest.
FreeType is selected under its FTL alternative, not GPL; AGG uses its permissive
2.3 notice. The aggregate ICU notice includes GPL text for build helper
scripts and ICU4J documentation scripts; those files are outside the selected
ICU4C C++ GN source targets. These paragraphs remain intact in the distributed
notice. The LLVM aggregate notice also retains its upstream compatibility text.
The package now carries Brotli, libyuv and Rust standard library notices.
The complete Rust notice includes descriptions of development dependencies.
Neither rug nor gmp-mpfr-sys appears in the Rust standard library lockfile at
the toolchain revision reported by both archives. Notice files alone cannot
establish which objects were linked into a prebuilt library.
This statement concerns selected PDF components; OS and compiler runtimes retain
their separate licenses.

## Native C++ DjVu decoding

The native DjVu component compiles Reader's own C++ source. Selected decoding
algorithms and container layouts adapt the MIT-licensed production portions of
[djvu-rs 0.46.0](https://github.com/matyushkin/djvu-rs/tree/c8e86c93214f9f10093c2c696945cfef0c9e500d),
Copyright (c) 2026 Lev Matyushkin. Preserve `licenses/djvu-rs-LICENSE.txt` and the
[component attribution](src/formats/djvu/NOTICE.md) in source and binary copies.
Adapted files identify both Reader's BSL-1.0 terms and the retained MIT terms.
The upstream project's [source statement](https://github.com/matyushkin/djvu-rs/blob/c8e86c93214f9f10093c2c696945cfef0c9e500d/SOURCES.md)
describes specification-based production decoding. Upstream tests, including
reference transforms, and encoders/examples/corpus are excluded from this port.

No Rust/Cargo, JavaScript, DjVuLibre or djvudec code is built, linked or invoked
by Reader. Original committed test artwork was encoded offline; producing or
comparing fixture data is separate from Reader's build/runtime dependency set.
This selection introduces no GPL/LGPL/AGPL application component and does not
change Reader's BSL-1.0 project license. OS/compiler runtime terms remain separate.

## Native CHM reading

CHM container/LZX behavior adapts the MIT-licensed production files of
[CHMate](https://github.com/Alpaq92/CHMate/tree/03cd69876e2efafc929a699fba3065c406df2786),
Copyright (c) 2026 Roman Chojnacki. Preserve `licenses/CHMate-LICENSE.txt` and
[the component attribution](src/formats/chm/NOTICE.md) in source and binary copies.
Only native C++ is compiled; no JavaScript runtime, libmspack or external CHM
converter is a build/runtime dependency. The selected adaptation adds no
GPL/LGPL/AGPL application component and leaves Reader's BSL-1.0 license unchanged.

## Local library catalogue

Reader statically compiles the official SQLite 3.54.1 C amalgamation for its
local catalogue; it does not depend on a system SQLite installation. SQLite is
in the [public domain](https://sqlite.org/copyright.html), independently of
Reader's BSL-1.0 license. SQLite shell scripts and GPL/LGPL components are not
included in this selection.

## HTTP and TLS for OPDS

Reader uses [Boost 1.93.0](https://github.com/boostorg/boost/releases/tag/boost-1.93.0)
(Asio, Beast, URL and prerequisites) under the
[Boost Software License 1.0](licenses/Boost-LICENSE.txt).
Windows HTTPS uses the system Schannel provider through SSPI. Linux statically
links [Mbed TLS 3.6.6 LTS](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.6)
under its **Apache-2.0 alternative**, including its Apache-licensed Everest and
p256 helpers. The GPL alternative is not selected. See the retained
[Apache license and copyrights](licenses/mbedtls-APACHE-2.0.txt).

Reader uses the operating system trust store or CA bundle and verifies
certificates and hostnames. The transport does not require OpenSSL at runtime.
No GPL/LGPL application component is added. Reader remains BSL-1.0.

Pinned source archive SHA-256 values:

- Boost: `86e28244650fe9204838a7e74fd08e3a31ba4913cafe9cd9e4da30fa192646e5`
- Mbed TLS: `8fb65fae8dcae5840f793c0a334860a411f884cc537ea290ce1c52bb64ca007a`

## Text encoding detection

Reader statically links the four library translation units of Google's
[Compact Encoding Detection](https://github.com/google/compact_enc_det) at
`d127078cedef9c6642cbe592dacdd2292b50bb19`, under
[Apache-2.0](licenses/compact-enc-det-LICENSE.txt), Copyright 2016 Google Inc.
The source archive SHA-256 is
`64ac9ec452931253e687939198fbd7236d764f3670bfcb61b3b7f6c40d5332e0`.
Upstream test/fuzz targets and downloading build scripts are not included.
The build produces a marked modified detector translation unit: for
`QUERY_CORPUS` with no charset hint, it omits the implicit HTML Latin-1 default.
The statistical reliability signal and real charset hints remain unchanged.
`cmake/EncodingDetectorSource.cmake` records and checks this integration change;
the downloaded source remains unchanged.
The already linked Apache-2.0 Lexbor encoding module supplies additional codecs;
its existing license notice continues to apply. No external converter process
or detector DLL is required.

## Native hyphenation data

Portals includes American English and Russian patterns from
[tex-hyphen](https://github.com/hyphenation/tex-hyphen/tree/5684c0f51c0b81133db2efbe60a408b4155a3ff5)
revision `5684c0f51c0b81133db2efbe60a408b4155a3ff5`. The English patterns retain
Gerard D.C. Kuiken's copyright and permissive distribution notice; the Russian
patterns by Alexander I. Lebedev use LPPL 1.2 or later. Their terms are separate
from Reader's and Portals' BSL-1.0 implementation licenses.

Binary packages retain `licenses/portals-hyphenation/` with the unmodified
upstream patterns, LPPL 1.3c text, derived arrays, their manifest, generator and
README describing provenance and changes. Preserve the complete directory.

## Optional native drawing font

Native Markdown math and diagrams can link Portals Drawing with the embedded
Noto Serif Regular, Noto Sans Regular and Noto Sans Mono Regular fonts, distributed under the SIL Open Font License 1.1.
The complete copyright and license text is in [licenses/NotoSerif-OFL.txt](licenses/NotoSerif-OFL.txt).
The fonts are not linked when all native graphics features are disabled.

## Standard PDF font advance measurements

The renderer uses original geometric outlines. No Adobe or installed font outlines
are included. `libs/pdf/src/fonts_metrics.hpp` adapts only printable ASCII advance widths
from eight Adobe AFM files for Helvetica and Times variants. Courier uses its
standard fixed advance of 600/1000 em. Modification: all AFM data except those
advance widths is omitted. Geometric glyph shapes are approximations, and are not
font-program substitutes that reproduce the original typeface.

Source mirror: https://github.com/matplotlib/matplotlib/tree/81d405f87606faa810220dc0917f46213a65e9cd/lib/matplotlib/mpl-data/fonts/pdfcorefonts

Original copyright notices (preserved verbatim):

```text
Comment Copyright (c) 1985, 1987, 1989, 1990, 1997 Adobe Systems Incorporated.  All Rights Reserved.
Notice Copyright (c) 1985, 1987, 1989, 1990, 1997 Adobe Systems Incorporated.  All Rights Reserved.Helvetica is a trademark of Linotype-Hell AG and/or its subsidiaries.
Comment Copyright (c) 1985, 1987, 1989, 1990, 1993, 1997 Adobe Systems Incorporated.  All Rights Reserved.
Notice Copyright (c) 1985, 1987, 1989, 1990, 1993, 1997 Adobe Systems Incorporated.  All Rights Reserved.Times is a trademark of Linotype-Hell AG and/or its subsidiaries.
```

The complete original README follows (trailing whitespace normalized; wording and punctuation unchanged):

```text
Font Metrics for the 14 PDF Core Fonts
======================================

This directory contains font metrics for the 14 PDF Core Fonts,
downloaded from Adobe. The title and this paragraph were added by
Matplotlib developers. The download URL was
<http://partners.adobe.com/public/developer/font/index.html>.

This file and the 14 PostScript(R) AFM files it accompanies may be used, copied,
and distributed for any purpose and without charge, with or without modification,
provided that all copyright notices are retained; that the AFM files are not
distributed without this file; that all modifications to this file or any of
the AFM files are prominently noted in the modified file(s); and that this
paragraph is not modified. Adobe Systems has no responsibility or obligation
to support the use of the AFM files.
```
