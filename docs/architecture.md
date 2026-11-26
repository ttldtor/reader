# Architecture

Reader separates book extraction, layout, image preparation and terminal presentation. Each stage owns the data needed after its caller returns. The native UI uses the public Portals application and widget APIs.

## Data flow and ownership

| Stage | Input | Owning result |
| --- | --- | --- |
| Format loading | A local path and `Limits` | `Document`: UTF-8 spans, paragraphs, image references, encoded resources, contents and anchors. |
| Code highlighting | Author token/language hints and bounded region text | Effective lexical roles and language provenance; text, links and block indices stay unchanged. |
| Layout | Immutable `Document`, width, alignment and pixel cell geometry | `Layout`: text/image rows and mappings from source blocks to rows. |
| Image preparation | A document-local encoded resource | Validated dimensions, decoded RGB pixels and scaled crops for the visible viewport. |
| Presentation | Portals cell frame and matching immutable `RasterFrame` | One bounded terminal transaction containing clearing, text, SIXEL and terminal-state restoration. |

XML, HTML and ZIP parser buffers are confined to loading. The returned document does not borrow parser memory or hold an open book file. An `ImageStore` retains shared ownership of its document; decoded image handles remain valid when a cache entry is evicted. No loader starts a converter process or downloads document resources.

`Document::anchors` maps canonical internal targets to source-block indices. `Span::link` retains internal links, and `Document::contents` carries explicit navigation or a heading fallback. EPUB targets include the source member path, so identical IDs in different chapters remain distinct. The UI resolves a target to a block, then uses the layout's block mapping to scroll. Back navigation records a logical reading location rather than relying on an old physical row number.

## Compiled HTML Help

The native CHM source validates the ITSF directory and keeps the input snapshot borrowed during synchronous loading. It provides bounded access to uncompressed section 0 and the LZX-compressed section 1; the first compressed-section read is cached within its independent budget. The loader selects default and contents topics, then visits remaining HTML topics, converting the selected text and assets through the shared markup pipeline into an owning `Document`. Topic order, internal navigation and authored/fallback contents are resolved before the source archive is released. No archive view escapes loading.

## Word 97–2003 binary documents

The DOC loader validates the CFB compound-file structure, resolves the Word document streams, then parses supported FIB/CLX text and properties into the same owning `Document` model used by other reflowable formats. CFB stream copies are separately bounded; parser work and directory entries have independent limits. Text-box stories are appended in logical order. No compound-file view or stream handle escapes loading.

## EPUB markup input

The package media type separates XHTML/XML from tolerant HTML parsing. pugixml owns the XHTML tree; Lexbor owns the HTML tree. A private borrowed markup-node view lets both inputs use the same semantic traversal. Views, decoded attribute storage and namespace lookup state remain confined to the synchronous load; `BlockWriter` copies the retained source text and metadata into `Document`.

XHTML preparation preserves empty-element boundaries and meaningful whitespace, resolves namespace URIs and decodes the supported character references once. The decoded-content reservation callback runs before semantic traversal and image resolution, so entity expansion and image reads consume the same aggregate archive budget in the correct order. Callback exceptions propagate; neither callbacks nor parser views are retained by the returned document. See [XHTML input rules](formats.md) for compatibility and validation limits.

## Independent MOBI parsing

`libs/mobi` is a standard-library-only C++23 target, `mobi::core`. Its public
`mobi::parse(span, limits)` borrows input only for the call and returns an owning
`mobi::Book`. It performs no filesystem, network, process, terminal or image-decoder
operations. Independent calls share no mutable parser state. The standalone CMake
package can be installed and consumed without configuring Reader or Portals.

The core checks PalmDB records and MOBI/EXTH headers, selects the effective family,
expands bounded text records and reconstructs MOBI6 or KF8 sections. It normalizes
resource and internal link references before returning. The Reader adapter maps
core errors to `ReaderError`, converts HTML through `BlockWriter`, retains images
and resolves authored navigation to document blocks. Allocation failure remains
`std::bad_alloc` at both layers. No document borrows the core input or result.

This boundary permits later source extraction without moving the application's
layout, image cache or UI. The source API is experimental and has no stable ABI.
See the [core guide](../libs/mobi/README.md) for standalone build and installation.

## Code regions and lexical roles

HTML loading retains source language hints and supported token-class roles on
owning paragraphs/spans. Explicit preformatted/program-listing containers get
region identities. Legacy multi-line TT-first paragraphs are candidates rather
than unconditional code blocks. Contiguous paragraphs can share one source region
when HTML line breaks caused separate document blocks.

Before extracting a parsed markup body, Reader prepares optional CSS using the
pinned Lexbor tokenizer/parser. Only supported selectors and values are copied
into an owning temporary engine; it does not route XHTML through HTML parsing.
The complete style map is prepared before output, so CSS budget failure discards
that map rather than leaving a partially styled document. Maps borrow DOM node
identities only while their original parser document remains alive. CSS cache
reads share the EPUB expansion budget and retain no network or font loader.

A separate bounded Ruby pass can validate complete neighboring paragraph ranges
when the book title provides unambiguous language context. It records borrowed
node identities and owning group numbers; it neither changes the DOM nor emits
writer output. Extraction then preserves original code whitespace. Grouping
never fabricates author language metadata. Both prepared maps die before the
DOM and the returned `Document` owns all resulting text/navigation.

`highlightCode` resets effective annotations, selects bounded author/override/
heading/content evidence, and invokes a headless static Lexilla lexer. Weak book
language context is computed once from a bounded title and borrows immutable
registry storage only during this synchronous operation. It is not global
mutable document state. Recognized transcripts use one same-byte-length private
lexer buffer: prompt/output bytes are masked there, then semantic overlays are
projected onto the original text. This adds neither source characters nor
per-line lexer invocations. Existing region, annotation-byte and run limits
also bound transcript processing. Synthetic
line separators may provide lexer context across source blocks; they are never
inserted into the book. Byte styles are projected back onto the original owning
spans. Authored token roles take precedence. Layout keeps roles through grapheme
segmentation and applies the first code point's style to a complete grapheme.
The presentation theme maps roles to colors and preserves link selection styling.

The keyword/language catalogue is generated from pinned permissively licensed
Lexilla/SciTE data and checked in. Runtime and normal native builds need no Python,
external highlighting process, editor, JavaScript engine or working-directory
configuration files. Catalogue entries describe supported modes, while inference
confidence is assessed separately. See [code presentation](formats.md#code-presentation).

## Text and geometry

Paragraph geometry belongs to the owning document model, separately from source
text. Horizontal insets are fractions of the full viewport width; the signed
first-line indent is added to the left inset. Reflow reserves at least two cells
for text where possible, scales excessive left/right insets together, and clamps
the first row independently. PRE uses the same insets while preserving its
logical tab stops. Vertical spacing is rounded to terminal rows and capped per
side by LayoutOptions::maxParagraphSpacingRows (default two; zero hides it).
Spacing rows participate in the existing total row limit and block anchors;
synthetic indentation/spacing never becomes searchable source text. Non-finite
geometry is rejected before numeric conversion. A zero geometry preserves the
previous layout of importers that do not supply paragraph metrics.


The layout uses Portals text segmentation and width policy to wrap graphemes into terminal cells. It sanitizes terminal controls before display and preserves span styles and links while wrapping. A source-block anchor records progress through a block; after width or alignment changes, layout restoration finds the closest corresponding row. This keeps a reading position meaningful across reflow without promising an exact character offset.

Images need a second coordinate system: pixels. Reader captures the terminal's cell width and height with a `CSI 16 t` query before starting the Portals event loop, or takes an explicit `--cell-size WxH`. Geometry is fixed for the session. The result is terminal graphic geometry, not a guessed Windows console font metric. Changing the terminal font requires a new geometry query or override. The initial Windows probe retains unrelated input records, but queue reinsertion cannot preserve FIFO against keys typed concurrently with the probe; an explicit cell-size override bypasses it. On Linux, a temporary Portals `TerminalSession` owns the bounded geometry query and restores POSIX modes and descriptor flags before the managed native session opens. Its owning byte prefix is delivered before input retained by native startup. The parser excludes bracketed-paste contents and bytes queued before the query from geometry matching. A failed startup consumes any bytes already read; it cannot safely reinsert them into a POSIX input stream. An explicit cell size skips this preflight on both platforms.

Encoded images stay in `Document::resources`. Decoding is lazy and bounded. Visible image portions are scaled/cropped, then encoded as complete SIXEL DCS payloads with an RGB332 palette. This reduces color precision; it is not lossless image reproduction. Text-only mode displays an illustration placeholder instead of SIXEL.

## Lazy fixed pages

Reflowable `Document` remains the text path. `PageSource` owns an immutable logical page index and exposes worker-side owning RGB results. `ComicSource` retains its encoded-page interface as a compatible `PageSource` adapter. CBZ reads open an independent file/archive operation; folder reads reject changed metadata and unsafe links. Neither stores all encoded pages. Explicit source opening/indexing performs synchronous metadata I/O.

`PageModel` adapts a paged source to public Portals `Model`, `BackgroundLatest` and background jobs. The UI requests a page outside tree frames; a borrowed host executor reads and decodes it. After scheduler dispatch, `service()` publishes current readiness and samples a model pin without domain I/O. Superseded requests cannot publish as current. Snapshots, service and paint do not read files or decode images. Source-resolution RGB is immutable within a model data revision. Fit, zoom and pan belong to `PageViewSettings`; changing them never rewrites the same model revision with different pixels.

A byte-charged LRU stores up to three explicitly requested ready pages. Eviction drops a cache owner but does not uncharge pixels still pinned elsewhere. Crop scaling allocates only the visible rectangle, not an enlarged full page. SIXEL tiles use the existing bounded exclusive terminal path. The RGB cap excludes encoded input, decoder scratch, crops, tile payloads and process overhead. Adjacent-page prefetch is not implemented.

The application owns a single-worker `BackgroundPool` outside the UI scene and lends it to both the Portals runner and `PageModel`. Normal stop and exception unwinding retire the model while its tree is alive. The host then stops and joins the pool; pool destruction also outlives terminal/scene cleanup. Worker captures own source/cache/request data and never borrow widgets or the UI controller. Cooperative cancellation does not promise interruption of a blocked OS read.

## Standalone plain text

The format dispatcher keeps the original two-argument `loadBook` API and adds explicit `LoadOptions` for text decoding and paragraph policy. `decodeText` owns the validated UTF-8 result, normalizes CRLF/lone CR, checks Unicode scalars/surrogate pairs and charges output before appending. Legacy encodings are explicit; undefined mappings and NUL fail instead of repairing a malformed book. TXT construction respects block and retained paragraph bounds; no source view escapes loading.

Reflow joins adjacent nonblank lines; literal mode preserves individual logical lines, indentation, tabs and empty lines, without a phantom final row after a line terminator. Encoding/paragraph choices belong to the session. TXT positions use separate store profiles for those choices, keeping the existing XML state format and other e-book/comic state behavior unchanged. Changing the declared decoding or paragraph policy therefore cannot restore an incompatible TXT block index.

## Book text search

Reader uses the pinned Portals model-backed `FindBar`, with the same application-owned background pool as comic pages. No book I/O or text scan runs from painting. An immutable `ModelSnapshot<BookSearchRow>` owns a `shared_ptr<const Document>` and bounded paragraph descriptors. Each row derives its owning canonical text on demand through a thread-safe cache; source reads only borrow already-owned descriptors. Projection and snapshot destruction are safe on the final worker or UI owner thread. A pin may keep a replaced book alive until cancelled work retires.

`paragraphLayoutText()` is the shared source for search and layout sanitization. It keeps PRE line feeds/tabs and substitutes other terminal controls before assigning logical UTF-8 offsets. `TextRow` owns coalesced source/rendered byte mappings through soft wrapping, tab expansion and justification. `renderedMatchRanges()` expands an overlay to complete rendered graphemes; `Layout::rowForTextRange()` finds the first visible intersection, with a nearby row fallback for omitted separators. Leading alignment cells are not source text. Painting only changes the selected range's presentation; the original document and syntax roles remain unchanged.

The source uses stable block identities and monotonically newer model revisions. Book replacement clears the query and publishes an empty source. Selected callbacks require both the current FindBar identity and Reader book/source revision; stale worker completions cannot jump into another book. Escape explicitly clears the accepted query and overlay before restoring the opening anchor. Enter in the query editor commits the found position. Search limits bound logical source/query/result work, not transitive document RSS or all temporary allocations. Literal matching is case-sensitive, within one paragraph, without Unicode normalization or regex; image-only books have no searchable text.

## One terminal output owner

Portals owns application lifecycle, input decoding, focus, menus, frames, text painting and the text-cell diff. Reader supplies the document pane and an exclusive `MixedTerminal` decorator around the native terminal. The Portals SDK and its Canvas implementation are unchanged.

The document pane leaves every raster-covered cell blank in the matching text frame. Reader prepares immutable, clipped raster placements before the terminal accepts a frame. Each `RasterPlacement` has a cell rectangle and an `opaqueCells` rectangle: only pixels wholly inside those cells are guaranteed opaque. An empty or unknown opacity rectangle makes the full placement opaque area unknown and causes all previously covered cells there to be cleared.

For a replacement frame, `MixedTerminal` clears old image cells not covered by proven opaque pixels before writing text. It then writes the Portals cell update, the next SIXEL DCS payloads and terminal-state restoration. Synchronized output (`CSI ? 2026 h` / `CSI ? 2026 l`) wraps that owned transaction; one logical cell byte remains uncredited until the full transaction completes. Thus a partial DCS cannot publish its matching text frame early. The document frame has no fixed title; its status footer shows progress and the current reading/contents mode; a separate changing presentation marker is reserved internally to ensure a nonempty cell update when an image-only scroll changes no text.

The decorator retains an accepted transaction until it drains or terminates. Replacing a desired raster frame does not replace bytes already accepted by the terminal. Each raster frame retains the terminal extent used for its preparation. If the live extent changes before submission, the adapter suppresses that stale raster and commits an owning empty raster observation; the resize event then prepares fresh geometry. This avoids rejecting a normal resize or recording pixels that were never sent. Its write accounting translates transport progress through prefix, cell payload, raster payload and suffix back into Portals' logical cell-byte progress. Partial writes must not make the application acknowledge a cell update before its associated transaction completes.

On normal close, the exclusive native owner sends CAN and ends synchronized output with `CSI ? 2026 l` before restoring the terminal. After uncertain output failure, it joins the writer and sends CAN; Windows Terminal resets synchronization automatically after roughly 100 ms. That reset is not a hard display deadline. The owner does not replay uncertain bytes or race them with a second writer. Close drains its own pending output within the close budget and restores terminal state; it does not stop unrelated processes.

## Reading state

`PositionStore` writes small per-book XML records. On Windows the default directory is `%LOCALAPPDATA%\Reader\positions`; Linux uses an absolute `$XDG_STATE_HOME/Reader/positions` or otherwise `$HOME/.local/state/Reader/positions`. `--state-dir` selects another directory and `--no-state` disables persistence. Windows and Linux default state stores are separate. Identity includes canonical book path, file size and modification time. A stale or malformed record is ignored; filesystem failures remain observable errors.

Version-2 state contains a logical source-block position, width, default alignment and image preference. Fixed-page records add a stable page ID, source manifest fingerprint, fit, zoom and pan. A changed manifest invalidates restoration; directory identity alone is insufficient. Version-1 text records remain readable. Explicit command-line preferences take precedence over restored preferences. Saves replace a temporary file atomically, avoiding a partially overwritten position record after an interrupted write.

POSIX modes and file descriptor flags are restored on normal exit and handled setup failures. Abrupt process termination, including an unhandled signal or a terminal disconnect, can prevent restoration.

## Failure boundaries

`ReaderError` carries an owning message and a stable failure category: I/O, invalid document, unsupported format, unsupported DRM, resource limit or invalid image. Allocation failure remains `std::bad_alloc`. Resource limits constrain inputs and retained/expanded content, not total process RSS or all temporary allocations made by dependencies. The UI and CLI translate failures into a user-visible diagnostic and an exit status.

See [format contracts](formats.md), [developer checks](developers.md), and the public declarations in `include/reader` for the concrete interfaces.

Standalone Markdown is decoded by the shared strict text decoder and parsed with
pinned native MD4C callbacks. The adapter owns styles, code language labels,
heading aliases, note links and all output text. Callback failures are rethrown
only after returning from the C parser. Deferred image URIs are resolved by
`LocalSource` after the complete text budget has been admitted; block replacement
for remote alternatives preserves source indices and anchors. The local context
canonicalizes paths, caches repeated payloads and charges aggregate asset bytes.
Markdown state profiles depend on encoding, independently of TXT paragraph mode.

Standalone HTML/XHTML reuse the existing Lexbor/XML parsing and semantic walker.
`loadStandaloneMarkup` owns the local resource context, callbacks and writer for
one synchronous load. CSS callbacks cannot escape it. Image URI callbacks defer
payload reads until the completed final text model is admitted. `fragmentLinksOnly`
is set only for standalone documents; container defaults and cross-member
navigation remain intact. HTML decoding policy participates in its state profile;
XHTML follows the XML declaration and BOM instead of a text-option override.

DOCX uses the shared owning ZipArchive and OfficePackage context. Generic XML
preparation reuses the same scalar/entity/namespace checks as XHTML; the XHTML
wrapper retains its additional html/body constraints. OfficeXml is a stable,
nonmovable owner; moving unique_ptr handles does not move its DOM or invalidate
namespace views. Prepared DOM values remain immutable during extraction.

The DOCX adapter retains part owners while relationship/style nodes are borrowed.
Its style graph resolves with explicit UNRESOLVED/RESOLVING/READY states and cycle
checks. It emits owning paragraphs/anchors and defers image part names. OfficePackage
resolves final identifiers and admits the complete model before reading raster
payloads. No ZIP/XML handle or borrowed node becomes part of the returned Document.
The bounded three-argument BlockWriter is used for Office import; existing callers
keep the original two-argument behavior.

The ODT adapter shares the OfficePackage lifetime and admission boundary. It
resolves ODF namespace URIs, keeps content/style/meta owners during traversal,
then returns an owning Document. Semantic note and bookmark navigation uses the
same renderer/search/state path as other text formats; no office process is
started. The bounded mimetype member joins the per-part text ledger before
final raster admission.

RTF is a native stream adapter rather than an XML/ZIP adapter. Its scoped parser
borrows input synchronously and returns the same owning Document model. Deferred
picture ranges borrow only until loading finishes; final resources own encoded
bytes. Paragraphs, code regions, headings, internal links and note backreferences
then follow the existing layout, search, navigation and state code paths.

### CB7 page source

CB7 reuses ComicSource, the immutable Portals page model, raster viewport and
position storage. libarchive and liblzma belong to one synchronous worker read;
no archive cursor, callback buffer or decoded view escapes it. A thread-local
budget remains alive through archive destruction, and distinct worker calls own
independent contexts. Generated7zip allocation/work hooks include compressed
headers and discarded solid predecessors. See [format limits](formats.md#cb7--7z-comics)
for the exact admitted allocation scope and supported codecs.

### Recent-book navigation

`RecentStore` owns a bounded metadata-only MRU file beside position records.
Canonical paths identify local entries; titles are presentation metadata. Normal
successful interactive opens promote an entry; inspection and disabled state do
not read/write it. Missing paths remain visible without eager book loading.
The common navigation widget paints owning text runs for contents and recent
books. Recent activation publishes an owning pending path; ReaderChrome processes
it after dispatch, outside the widget borrow, through the ordinary book-open
transaction. A failed book load preserves the current document and history view.

### Native PDF source and direct pixels

`PageSource` separates immutable metadata from `renderPage()` worker operations.
Its borrowed pixel-admission callback is invoked exactly once before allocating
RGB storage, with the required width*height*3 bytes. Rejection propagates without
allocating pixels. The callback cannot escape the call. Returned RGB is owning;
the source retains no pixel alias, so PageModel can keep its existing final-owner
byte accounting. Geometry, byte count, admission and actual capacity are checked
before publication. Existing ComicSource implementations keep `readPage()` and
container kind; the adapter probes/decodes their owned encoded bytes through
ImageStore without an extra image serialization roundtrip.

The native PDF source supplies already indexed page descriptors, title, geometry
and optional authored outline. At rendering, PDFium borrows an RGB-owner's buffer
as BGR storage; conversion to RGB24 happens in that same owning buffer after the
native render session has closed. No parser pointer or bitmap view is published
through the Portals model. Metadata getters and model reads perform no I/O.

A shared library owner keeps PDFium initialized until its live sources and native
sessions have retired. All PDFium calls, including native destruction, use the
process-wide mutex. Per-source file callback state outlives its native document;
callback exceptions are captured and rethrown after returning from the C API.
Pixel-admission callbacks run outside the native mutex, so application budget
handling does not reenter it. Progressive render steps release the lock between
native calls and observe cancellation; this does not promise interruption inside
an arbitrary native parser or operating-system call.

The generic paged viewport, latest-intent model requests, RGB cache, SIXEL tiles,
fit/zoom/pan, authored contents/page fallback, position storage and recent books
are reused. There is no PDF text-layout/search model in this implementation.

### Native DjVu source

The native C++ DjVu adapter, which requires no Rust runtime or external
converter, indexes single-page DJVU/PM44/BM44 or bundled DJVM containers, titles
and NAVM outlines without rendering pixels. It owns one
bounded compressed-source snapshot; page rasters are decoded lazily. Bundled
INCL dictionary references resolve only within that snapshot. INFO rotation and
gamma, JB2 masks/palettes, IW44 planes and compound foreground/background
composition produce the source RGB raster. `--djvu-subsample` accepts `auto`
or an explicit integer factor from 1 to 16. Auto chooses a factor to fit the
output pixel cap; it fails if no factor up to 16 fits. Explicit 1 requests full
source resolution. This reduction precedes ordinary view zoom and does not alter
source page identity or positions.

Every render has an independent decoder context with a strict 256 MiB cap on
decoder element and backing storage, plus work and native-pixel bounds and
cooperative cancellation. Allocator bookkeeping, including debug STL proxies,
is outside the storage cap but is included in private used/peak accounting and
released with the context. The caller admits final RGB bytes before allocation;
that owning output is separate from the compressed source and decoder storage.
Rendering can therefore run concurrently without sharing codec state. These
limits do not cap process RSS. External components, SecureDjVu and Smmr/BGjp/
FGjp codecs fail as unsupported. DjVu text extraction, OCR, reflow and search
are not implemented.
