# Native MOBI parser core

Experimental C++23 core for unencrypted MOBI/AZW/AZW3. It accepts a memory span and
returns owning UTF-8 sections, encoded resources and navigation. It has no dependency
on Reader, Portals, a terminal, a browser or an image decoder. It performs no file,
network, process or UI I/O. The caller supplies the input bytes and consumes the result.

```cpp
#include <mobi/book.hpp>

mobi::Book book = mobi::parse(bytes);
for (const auto &section : book.sections) {
  consumeHtml(section.id, section.html);
}
```

`bytes` is a span over caller-owned memory that must live until `parse` returns.
Every result value owns its data afterward. `consumeHtml` represents client code;
no renderer is supplied by the core. Typed `mobi::Error` reports malformed data,
unsupported content, encryption and limits. Allocation failure remains `std::bad_alloc`.
Independent calls share no mutable parser state. The source API is experimental;
there is no stable ABI or published standalone release.

## Build without Reader

From a suitable compiler environment (Developer PowerShell for MSVC):

```powershell
cmake -S libs/mobi -B build/mobi-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/mobi-release
ctest --test-dir build/mobi-release --output-on-failure
```

The same commands work with native Linux GCC. No Portals SDK, archive manager or
network download is required by this subproject. Tests consume the committed original
fixtures; Go/Node helpers used to establish corpus provenance are not runtime or build
requirements for clients.

## Install and consume

```powershell
cmake --install build/mobi-release --prefix C:/path/to/local-mobi
cmake -S libs/mobi/tests/consumer -B build/mobi-consumer -G Ninja -DCMAKE_PREFIX_PATH=C:/path/to/local-mobi
cmake --build build/mobi-consumer
ctest --test-dir build/mobi-consumer --output-on-failure
```

An external consumer uses `find_package(mobi CONFIG REQUIRED)` and links `mobi::core`.
Install does not register a system package or change compiler configuration.

## Bounds and scope

`mobi::Limits` exposes input, expanded-content, metadata, resource, entry, recursion
and work budgets. These are parser content/work charges, not total process RSS;
intermediate storage and allocator overhead can coexist. Invalid ranges and encrypted
inputs fail before their corresponding data is decoded. Layout/CSS, image/font
rendering, DRM decryption, KFX and PDF are outside this core.

Optional legacy textual `filepos` links tolerate unusable destinations. Empty,
non-decimal, overflowing, out-of-range or UTF-8-splitting values do not prevent
reading the surrounding text. One valid position takes precedence over an authored
`href`; one unusable position can retain a single `href` fallback. Repeated
position/href attributes disable the ambiguous legacy destination. Unusable
position attributes are removed and their visible label/children survive.
Structural navigation, resources, compressed data and parser budgets remain
strict; malformed optional links are never redirected to position zero.

Qualification includes full published
[SICP](https://github.com/twcamper/sicp-kindle/blob/ac3391c200c0796b376c80d97913e1d359a87994/sicp.mobi)
(HUFF/CDIC in both hybrid parts),
[Pro Git](https://github.com/marcelmay/lib-mobi/blob/f561c201d447a3498af60be7f33fd08b7ea3067d/core/src/test/resources/progit-en.984.mobi)
(combined MOBI6/KF8 with auxiliary flow data), and
[The Origin of Species](https://github.com/kroo/mobi-python/blob/e442fe03f2b5de670a37c4ae755df282b980d1ce/test/CharlesDarwin.mobi)
(PalmDOC MOBI6/Windows-1252). Those books are private corpus inputs and are not
bundled with the library.

Read [NOTICE.md](NOTICE.md) for the upstream MIT attribution. This component is still
part of Reader's source tree; its target boundary and installed-consumer checks make
later extraction possible without assigning an unrelated project license.

## License

Original code uses [BSL-1.0](LICENSE.txt). Adapted MOBI/KF8 portions also retain the MIT terms and John Factotum's copyright identified in [NOTICE.md](NOTICE.md). Installation retains the complete BSL and MIT texts with that provenance notice.
