# Reader PDF core

ReaderPdfCore 0.3 is a standalone C++23 library. It has no Reader, UI, PDFium,
filesystem, network or process dependency. It owns the source bytes. Document prepares all
pages at open. IndexedDocument builds an immutable page directory and compiles
individual pages on request. Each render returns an independent RGB24 image.

## Supported document profile

- Classic cross-reference tables, cross-reference streams, revision chains,
  compressed objects and PNG row predictors for cross-reference data.
  The newest entry wins even when it frees an older object. A validated
  first-page cross-reference table or stream can refer forward to the main
  section of a linearized file. Hybrid sections can supplement a classic
  table with a cross-reference stream. Hint tables are not used.
  A local opening destination can be validated without following it.
  Structure tags and descriptive metadata do not change the page raster.
  Page geometry and resources can be inherited. The renderer applies CropBox,
  nonzero origins and quarter-turn rotation.
- One content stream or a sequence of streams, including Flate compression.
  Graphics state spans stream boundaries. Form and image XObjects, text and
  paths are painted in content order. The embedding application supplies
  synchronous stream expansion and enforces the given output limit.
- Lines, rectangles, cubic curves, nonzero and even-odd fills, solid and dashed
  strokes, joins, caps, affine placement and bounded clipping paths. A
  nonsingular pen can be scaled or sheared independently of the page clip.
  Colored tiling patterns support bounded axis-aligned cells with local
  resources. DeviceGray, DeviceRGB and approximate
  DeviceCMYK colors are supported. The process-color approximation interpolates
  81 reference patches, without ICC color management. Indexed palettes,
  Separation and single-channel DeviceN support selected tint functions.
  Multi-ink DeviceN accepts named CMYK process channels with verified
  projection tables or zero-insertion transforms. Selected CalRGB spaces
  are approximated by RGB. Print-only black generation and undercolor
  removal are not applied to RGB output. Embedded OPI previews are rendered
  without resolving external artwork.
  The renderer handles constant alpha, Normal and Multiply blending,
  luminosity masks and axial and radial shading. Text and path edges use fractional pixel
  coverage. Sampling is local to the spans of each path, with no full-page
  supersampling buffer. Consecutive glyphs in a run reuse sparse coverage
  storage. Integral span interiors contribute the full scanline weight.
  A top-level isolated DeviceRGB page starts on its own surface. Identity
  transfer and default print settings are accepted. The continuous-tone
  output does not simulate halftone screens or evaluate spot functions.
- Scans use nearest-neighbor sampling at output pixel centers by default.
  Axis-aligned scans reuse a bounded strip of column coordinates and a
  local table for single-channel colors. Interpolate requests use bilinear
  filtering of mapped colors. The core decodes common Group 3 and Group 4
  CCITT Fax scans and JBIG2 generic regions (arithmetic or MMR), Huffman
  symbol dictionaries and text regions, including shared global segments.
  Monochrome image decoding begins after raster admission. JBIG2 refinement,
  aggregate symbols, arithmetic text and halftone regions are unsupported.
  Fax extension mode and damaged-row recovery are unsupported.
  One grayscale image soft mask may have independent dimensions, Decode
  and interpolation. Nested image masks and Matte preblending are unsupported.
  Unfiltered inline images accept one-bit stencils and eight-bit device colors.
  External callbacks provide JPEG, JPEG 2000 and Flate decoding. Reader's
  JPEG adapter preserves four CMYK channels, including YCCK conversion.
  JPEG 2000 requires an explicit color space and matching sample planes.
  Raw/Flate samples support 1, 2, 4, 8 and 16 bits with row padding and selected
  PNG or TIFF predictors. One-bit Flate gray scans and stencils stay compressed
  until render admission. For those images the decoder receives packed byte
  width ceil(image width / 8), authored height and one component. The core
  checks the returned packed size and expands rows with separate work and
  decoded-sample charges. Other extended packed/predictor profiles use the
  Inflate callback during page compilation and own normalized samples.
  Stencils paint zero samples in the current fill color, honoring Decode
  inversion. ICCBased spaces use their authored Alternate or corresponding
  default device space, requiring matching component counts and unit ranges.
  This fallback does not implement ICC color management. Missing decoders are reported before pixel admission.
- Text matrices, spacing, leading, rise, horizontal scaling, string and array
  operators and rendering modes 0 through 3. Clip-only text (mode 7)
  accumulates glyph contours until the end of the text object. Modes
  combining clipping and painting are unsupported. The twelve Helvetica, Times
  and Courier variants use [standard advances](NOTICE.md) and original
  approximate curved outlines for printable ASCII and selected punctuation
  and accented letters. Stroke weight, slant and
  serifs are synthetic. Outline-only text can show internal edges where
  independent strokes meet. Embedded TrueType
  supports simple and composite glyf outlines without executing hint programs.
  Supported mappings include WinAnsi, MacRoman, Macintosh TrueType cmap
  formats 0 and 6, and horizontal Identity-H CIDFontType2 with identity
  glyph mapping. Missing ToUnicode data can leave replacement characters
  in extracted text. Embedded Type 1 FontFile programs support bounded
  outlines, local subroutines, seac and flex without a PostScript interpreter.
  Embedded Type1C and CIDFontType0C programs with Type 2 outlines support
  local and global subroutines, Differences and bounded curve subdivision.
  Explicit PDF mappings may override CFF ExpertEncoding. Glyphs that still
  require the built-in ExpertEncoding table remain unsupported.
  Hint instructions do not move outlines. PDF widths control advances.
  For selected missing faces such as Arial and Calibri, the extended
  profile substitutes approximate shapes using the supplied advances.
  Some Symbol and Dingbats characters are approximations. Stroked glyphs
  coalesce short monotone runs with at most 1/8 pixel centerline deviation.
  These substitutions do not reproduce the original typography.
- Document::pageText returns borrowed UTF-8 in content order. Line breaks
  and spaces can be inferred from positioning. There is no OCR or reconstruction
  of reading order across columns. Document::outline exposes local page
  destinations, including named destinations. Keep the document alive while
  using either borrowed result. IndexedDocument::pageText returns an owning string.

Unsupported features include encryption, visible annotation appearances,
interactive form fields, isolated Form XObjects and knockout groups,
CFF2, vertical text and general font substitution. The core does not execute
PDF actions.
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

Document::open classifies page programs before publishing the document.
For a large source, pass explicit limits and an inflater to IndexedDocument::open.
Keep the inflater available separately and supply it to pageText and renderPage.
No callback is stored. The source and index remain resident while any handle
exists. Each request owns its own temporary objects, glyphs and page program.
The index, page compiler and rasterizer each start with a fresh budget.
An accepted index does not establish that every page is supported.
Applications that can switch engines only at open should select Document
and can set Limits::basicStructureOnly for conservative classification.
renderPage checks a required decoder, calls output admission exactly once, then
decodes and allocates output. Admission and decoding exceptions propagate. A
failure publishes no image. Failed admission skips DecodeImage. Stream
expansion through Inflate can already have occurred during compilation. Views given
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
