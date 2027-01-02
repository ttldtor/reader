# Reader PDF core

A standalone C++23 library for a deliberately bounded PDF scan profile. It has no
Reader, UI, PDFium, filesystem, network or process dependency. Its immutable source
is an owning byte vector. Independent rendering calls own their decoder state and
return owning RGB24 images.

## Supported document profile

The current implementation accepts a single classic xref revision with ordinary
indirect objects, a Catalog and a page tree. Page resources and geometry may be
inherited. The MediaBox starts at zero. CropBox must equal MediaBox. Rotation is a
quarter turn. The optional Info Title supports ASCII PDF strings and UTF-16BE,
with control whitespace collapsed and NUL terminating the displayed metadata.

Each page must contain exactly one complete, unmasked, noninterpolated 8-bit
DeviceGray or DeviceRGB image, with this complete content stream.

~~~text
q
W 0 0 H 0 0 cm
/Im0 Do
Q
~~~

W and H must equal the MediaBox dimensions. Whitespace, comments and escaped
PDF names are accepted. There must be exactly one XObject resource with the
referenced name. The image stream can be raw samples, DCTDecode JPEG or
FlateDecode. A synchronous caller-supplied decoder is required for encoded
images. The decoder returns the authored number of top-down component samples.
No decoder is bundled with the library.

The rasterizer uses nearest-neighbor sampling at output pixel centers and preserves the four page
rotations. It does not promise pixel identity with a different interpolation
kernel in another renderer.

Unknown rendering properties, multiple content streams, alternate transforms,
annotation appearances, fonts, masks, transparency, optional content, other
colors, extra drawing commands, object streams, incremental revisions and
encryption do not enter the supported profile. They require a compatible engine.
A missing render-time decoder also returns UNSUPPORTED before pixel admission.
An unsupported result must never be treated as a successful blank page.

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
count, depth, work and decoded images. Depth has an implementation ceiling of 256.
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

The standalone contracts cover RGB and Gray, image orientation, page rotation,
multiple pages, Unicode metadata, strict profile rejection, byte/depth/resource
limits, cancellation, decoder output size, admission ordering, callback exceptions,
reentrant replacement, concurrent rendering and escaped output ownership.
The tests generate their own ordinary PDF fixtures and need no external programs.

This is an experimental scan renderer. It does not replace a general PDF
interpreter. The embedding reader is responsible for preserving bookmarks,
source identity, metadata limits and broader document compatibility.

Primary references are [ISO 32000-2](https://pdfa.org/resource/iso-32000-2/) and its
[syntax errata](https://pdf-issues.pdfa.org/32000-2-2020/clause07.html). No part of
the library executes PDF actions or supplies script interpreters.
