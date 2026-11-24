# Third-party notices

Reader uses the following pinned components. The dependency archive URLs and SHA-256 checks are maintained in `cmake/Dependencies.cmake`. This inventory describes source licenses and the required distribution material; it does not assert that a binary package has already been assembled or checked.

## Direct dependencies

| Component | Pinned revision | License and original text | Distribution copy |
| --- | --- | --- | --- |
| Portals | `8725111acba89d37e973028e47f3bf760a52caa7` | Boost Software License 1.0, [LICENSE.txt](https://github.com/ttldtor/portals/blob/8725111acba89d37e973028e47f3bf760a52caa7/LICENSE.txt) | `licenses/portals-LICENSE.txt` |
| pugixml | `ee86beb30e4973f5feffe3ce63bfa4fbadf72f38` | MIT, [LICENSE.md](https://github.com/zeux/pugixml/blob/ee86beb30e4973f5feffe3ce63bfa4fbadf72f38/LICENSE.md) | `licenses/pugixml-LICENSE.md` |
| Lexbor | `e142a9b495064cd718cf442ffe23b51ea089d9d6` | Apache 2.0, [LICENSE](https://github.com/lexbor/lexbor/blob/e142a9b495064cd718cf442ffe23b51ea089d9d6/LICENSE) and [NOTICE](https://github.com/lexbor/lexbor/blob/e142a9b495064cd718cf442ffe23b51ea089d9d6/NOTICE) | `licenses/lexbor-LICENSE`, `licenses/lexbor-NOTICE` |
| libmobi | `906274205c11944b628da1c553b255acb1af7c55` | LGPL 3.0 or later in source headers; [COPYING](https://github.com/bfabiszewski/libmobi/blob/906274205c11944b628da1c553b255acb1af7c55/COPYING) contains LGPL 3.0 | `licenses/libmobi-COPYING`, plus the complete GPL 3.0 text |
| stb_image | `6b5799bae8a1fe3792691ef4b72ae26434c3e799` | MIT or public-domain alternative; Reader uses the MIT option. [LICENSE](https://github.com/nothings/stb/blob/6b5799bae8a1fe3792691ef4b72ae26434c3e799/LICENSE) | `licenses/stb-LICENSE` |

Portals supplies native UI/application facilities. pugixml reads XML, Lexbor parses HTML, libmobi reconstructs MOBI/KF8, and stb_image decodes raster images. Their names here identify actual dependencies and license holders.

## libmobi and static linking

The native build links libmobi statically. Distribution of that combined executable must follow the applicable LGPL terms, including notices and the required source/relinking material. Under the LGPL 3.0 section 4(d)(0) route, provide the library's corresponding source, local modifications, and application object code or source/build material in a form that lets a recipient relink against a modified compatible library. Preserve the permissions required for that relinking and debugging library modifications; supply installation information when the license requires it. A bare executable and a license link are not the complete static-link distribution arrangement. See the [official LGPL 3.0, section 4](https://www.gnu.org/licenses/lgpl-3.0-standalone.html) for the governing terms.

LGPL 3.0 incorporates GPL 3.0. A distribution must include complete copies of both license texts: upstream libmobi `COPYING` and the [GNU GPL 3.0](https://www.gnu.org/licenses/gpl-3.0.txt). The LGPL copy alone does not contain the incorporated GPL text. See also the GNU project's [instructions for including both texts](https://www.gnu.org/licenses/gpl-howto.html).

### Local miniz integration change

Reader reuses libmobi's bundled `src/miniz.c` implementation for ZIP reading. It does not compile a second miniz copy. `cmake/Mobi.cmake` makes one exact change in the fetched libmobi `src/miniz.h` wrapper: it replaces `#define MINIZ_NO_ARCHIVE_APIS` with `/* ZIP reader enabled by Reader. */`, and removes that same definition from the upstream `miniz` object's compile definitions. The other definitions remain: `MINIZ_NO_STDIO`, `MINIZ_NO_ZLIB_COMPATIBLE_NAMES`, `MINIZ_NO_TIME` and `MINIZ_NO_ARCHIVE_WRITING_APIS`.

The patch is idempotent. Before applying it, the integration restores the expected line in memory, normalizes CRLF to LF and checks the wrapper's SHA-256 against `06dba2ab8b4692efcd03a96fb026f8ea376328a83ff901f68ebf1413dd6d008a`. It fails on an unexpected wrapper. The modified wrapper and build integration must accompany the corresponding source when distributing the static executable.

libmobi's `src/miniz.c` carries Rich Geldreich's public-domain/Unlicense statement at its end. The wrapper is covered by libmobi's LGPL source notice. Preserve both; a public-domain compression implementation does not change the license of its wrapper or the rest of libmobi.

### Additional libmobi source notices

| Source | Notice to retain |
| --- | --- |
| `src/miniz.c` | Complete final public-domain/Unlicense statement; retain it in the corresponding source and a `licenses/libmobi-miniz-NOTICE.txt` copy. |
| `src/randombytes.c` | libmobi LGPL header and the embedded ISC notice for code derived from libsodium's random generator, Copyright 2013–2022 Frank Denis. Copy the complete embedded notice to `licenses/libmobi-randombytes-NOTICE.txt`. |
| `src/sha1.c` | Public-domain statements naming Steve Reid and James H. Brown. Preserve the original header in source and `licenses/libmobi-sha1-NOTICE.txt`. |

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
