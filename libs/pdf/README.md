# Reader PDF core

ReaderPdfCore 0.2 is a standalone C++23 library. It has no Reader, UI, PDFium,
filesystem, network or process dependency. It owns the source bytes and prepares
all pages at open. Each render returns an independent RGB24 image.

## Supported document profile

- One revision with a classic cross-reference table or a cross-reference stream,
  including compressed objects and PNG row predictors for cross-reference data.
  Page geometry and resources can be inherited. The renderer applies CropBox,
  nonzero origins and quarter-turn rotation.
- One content stream or a sequence of streams, including Flate compression.
  Graphics state spans stream boundaries. Form and image XObjects, text and
  paths are painted in content order. The embedding application supplies an
  optional synchronous Inflate callback to the four-argument open overload.
  It must enforce the supplied output limit during expansion.
- Lines, rectangles, cubic curves, nonzero and even-odd fills, solid strokes,
  joins, caps, affine placement and rectangular clipping. Strokes need a
  uniform orthogonal transform. DeviceGray, DeviceRGB and approximate
  DeviceCMYK colors are supported. Text and path edges use fractional pixel
  coverage. Sampling is local to the spans of each path, with no full-page
  supersampling buffer. Image interpolation is unchanged.
- Unmasked, noninterpolated 8-bit RGB or grayscale images use nearest-neighbor
  sampling at output pixel centers. Encoded images require the caller's JPEG
  or Flate decoder. Missing decoders are reported before pixel admission.
- Text matrices, spacing, leading, rise, horizontal scaling, string and array
  operators and rendering modes 0 through 3. The twelve Helvetica, Times
  and Courier variants use [standard advances](NOTICE.md) and original
  approximate curved outlines for printable ASCII. Stroke weight, slant and
  serifs are synthetic. Outline-only text can show internal edges where
  independent strokes meet. Embedded TrueType
  supports simple and composite glyf outlines without executing hint programs.
  Supported mappings include simple WinAnsi fonts and horizontal Identity-H
  CIDFontType2 with identity glyph mapping and ToUnicode bfchar/bfrange.
- Document::pageText returns borrowed UTF-8 in content order. Line breaks
  and spaces can be inferred from positioning. There is no OCR or reconstruction
  of reading order across columns. Document::outline exposes local page
  destinations. Keep the document alive while using either borrowed result.

Unsupported features include linearized layouts with forward references,
incremental revisions, encryption, annotation
appearances, transparency, masks, gradients, general clipping paths, dashed
strokes, CFF and vertical text. The core does not execute PDF actions.
Use a compatible renderer when a document is outside this profile.

## Build and use

~~~powershell
cmake -S libs/pdf -B build/pdf-core -DCMAKE_BUILD_TYPE=Release
cmake --build build/pdf-core --config Release
ctest --test-dir build/pdf-core -C Release --output-on-failure
cmake --install build/pdf-core --config Release --prefix install/pdf-core
~~~

The target is reader_pdf_core, with the alias reader_pdf::core. An installed
consumer uses find_package(ReaderPdfCore CONFIG REQUIRED) and links
reader_pdf::core. READER_PDF_BUILD_TESTS defaults to ON for a standalone build
and OFF for a subdirectory. READER_PDF_BUILD_DOCS=ON requires Doxygen and provides
the reader_pdf_core_docs target.

~~~cpp
#include <reader_pdf/pdf.hpp>

auto document = reader_pdf::Document::open(std::move(pdfBytes));
auto raster = document.renderPage(
  0, 144, 144, {}, [](std::size_t requiredRgbBytes) {
    // Reserve the caller's pixel budget before any image decoding.
  });
~~~

Output dimensions are selected by the caller, after page rotation. For PDF points,
DPI conversion is ceil(points * dpi / 72). The library's limits independently
bound the source vector, object/value count, cumulative syntax charges, page
count, depth, work and decoded images. Decoded image bytes accumulate across
placements in one render, separately from the returned RGB raster. Depth has an implementation ceiling of 256.
Source and decoded raster bytes remain separate owners. These limits are not a
process RSS limit. The callback must enforce declared decoder dimensions before
allocating its own sample buffer.

Document::open completely classifies every page before publishing the document.
renderPage checks a required decoder, calls output admission exactly once, then
decodes and allocates output. Admission and decoding exceptions propagate. A
failure publishes no image. A failed admission performs no decoding. Views given
to decoders and admission callbacks are borrowed synchronously and never retained.
The renderer retains its immutable source through reentrant callbacks. The
returned image survives destruction of every Document.

Error::code() distinguishes INVALID, UNSUPPORTED, LIMIT and CANCELLED.
std::bad_alloc and exceptions from user callbacks propagate unchanged. A
compatible-engine retry is appropriate only for a documented unsupported feature,
with the caller's limits and cancellation retained.

## Verification

The standalone contracts cover text, font mappings, glyphs, paths, mixed pages,
forms, object streams, outlines, image orientation, page rotation,
multiple pages, Unicode metadata, strict profile rejection, byte/depth/resource
limits, cancellation, decoder output size, admission ordering, callback exceptions,
reentrant replacement, concurrent rendering and escaped output ownership.
The tests generate their own ordinary PDF fixtures and need no external programs.

The embedding reader manages source identity, reading positions and compatibility.

See [ISO 32000-2](https://pdfa.org/resource/iso-32000-2/) and corrections for
[syntax](https://pdf-issues.pdfa.org/32000-2-2020/clause07.html),
[graphics](https://pdf-issues.pdfa.org/32000-2-2020/clause08.html),
[text](https://pdf-issues.pdfa.org/32000-2-2020/clause09.html) and
[outlines](https://pdf-issues.pdfa.org/32000-2-2020/clause12.html).
