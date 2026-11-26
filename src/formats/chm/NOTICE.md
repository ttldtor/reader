# Native CHM container and LZX attribution

Reader implements a native C++ CHM book source. Selected ITSF/ITSP storage layouts
and non-delta LZX behavior adapt production code from
[CHMate](https://github.com/Alpaq92/CHMate/tree/03cd69876e2efafc929a699fba3065c406df2786),
Copyright (c) 2026 Roman Chojnacki, under the MIT license. The exact selected
reference files are `src/chm/itsf.js`, `src/chm/content.js` and `src/chm/lzx.js`.
Retain [the full MIT notice](../../../licenses/CHMate-LICENSE.txt) with source
and binary distributions. Adapted files carry `BSL-1.0 AND MIT` SPDX identifiers.

This port compiles C++ only. No JavaScript runtime, CHM viewer, converter,
libmspack, GPL/LGPL/AGPL component or external extractor is linked or invoked.
Reader does not execute scripts, ActiveX, embedded programs or remote resources.
Independent test extraction is separate from build/runtime dependencies.

The selected upstream production files describe original specification-based
code; their retained credits mention behavior checks against other decoders.
That provenance statement and the pinned MIT source are the evidence for this
selection, not a claim of a legal certification or complete upstream-history audit.
