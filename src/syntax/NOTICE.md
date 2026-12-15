# Syntax data and engine sources

Reader uses the public Portals code-language catalogue and bounded syntax engine. It does not compile a separate Lexilla library or IDocument bridge. Reader retains format-specific language evidence, transcript overlays and byte-preserving annotation adaptation; lexer implementation and keyword facts are supplied by the coherent Portals SDK.

Pinned sources:

- Lexilla: ScintillaOrg/lexilla, 4f0cf899f01497e7f45ab4c5ffee1cdbf27f86b8.
- Scintilla headers: mirror/scintilla, c4f161912f4afff81b0697f52f78ad7f0620ac25.
- SciTE property data: mirror/scite, d166c05a44a7177c2771805267345d37adc1211f.

The common upstream permissive notice follows. Lexer-backed catalogue entries include programming languages, formats and approximate language/family profiles. Catalogue membership is not a guarantee of accurate heuristic identification or complete grammar coverage.

License for Lexilla, Scintilla, and SciTE

Copyright 1998-2021 by Neil Hodgson <neilh@scintilla.org>

All Rights Reserved

Permission to use, copy, modify, and distribute this software and its
documentation for any purpose and without fee is hereby granted,
provided that the above copyright notice appear in all copies and that
both that copyright notice and this permission notice appear in
supporting documentation.

NEIL HODGSON DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS
SOFTWARE, INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY
AND FITNESS, IN NO EVENT SHALL NEIL HODGSON BE LIABLE FOR ANY
SPECIAL, INDIRECT OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER
TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE
OR PERFORMANCE OF THIS SOFTWARE.