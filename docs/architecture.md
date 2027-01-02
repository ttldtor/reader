# Architecture

Reader separates book extraction, layout, image preparation and terminal presentation. Each stage owns the data needed after its caller returns. The native UI uses the public Portals application and widget APIs.

## Data flow and ownership

| Stage | Input | Owning result |
| --- | --- | --- |
| Format loading | A local path and `Limits` | `Document`: UTF-8 spans, paragraphs, image references, encoded resources, contents and anchors. |
| Code highlighting | Author token/language hints and bounded region text | Effective lexical roles and language provenance; text, links and block indices stay unchanged. |
| SDK source | Canonical immutable `Document` and scalar presentation | Bounded raw text/image fragments with typed block/byte anchors. |
| Layout | SDK source, final viewport and negotiated pixel geometry | SDK-owned bounded mixed-document or image-viewport frame. |
| Image preparation | A document-local encoded resource | Validated dimensions, decoded RGB pixels and scaled crops for the visible viewport. |
| Presentation | Portals text and Canvas image commands | One native SDK raster transaction, including clearing, partial-write accounting and terminal restoration. |

XML, HTML and ZIP parser buffers are confined to loading. The returned document does not borrow parser memory or hold an open book file. An `ImageStore` retains shared ownership of its document; decoded image handles remain valid when a cache entry is evicted. No loader starts a converter process or downloads document resources.

`Document::anchors` maps canonical internal targets to source-block indices. `Span::link` retains internal links, and `Document::contents` carries explicit navigation or a heading fallback. EPUB targets include the source member path, so identical IDs in different chapters remain distinct. The UI resolves a target to a typed SDK block anchor; the SDK worker proves and reveals it. Back navigation records a logical reading location rather than relying on an old physical row number.


For a resolved anchor, `PortalsDocument` also supplies the immediate preceding
block and the final block as canonical starts in the same presentation revision.
An absent predecessor proves the first block; hidden images use their text
alternative's anchor kind. These owning hints come from the immutable ordered
document and perform no image reads or decoding. The SDK uses them for local
scrolling and end navigation, retaining exact viewport-row provenance within its
bounded projection. Reader does not maintain a second rendered-row index.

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
Named Courier and Courier New families use a fixed-size decoded-name comparison;
quoted generic-family names keep their CSS meaning. A named monospace hint still
requires strong content evidence before paragraph whitespace is preserved as code.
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
heading/content evidence, and invokes the shared Portals finite syntax API. Weak book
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

The keyword/language catalogue and lexical implementation belong to Portals;
Reader has no separately linked Lexilla backend. The catalogue is generated from
pinned permissively licensed Lexilla/SciTE data and reviewed keyword facts. Runtime and normal native builds need no Python,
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
side by MixedDocumentOptions::maxParagraphSpacingRows (default two; zero hides it).
Spacing rows participate in bounded SDK viewport projection and logical block anchors;
synthetic indentation/spacing never becomes searchable source text. Non-finite
geometry is rejected before numeric conversion. A zero geometry preserves the
previous layout of importers that do not supply paragraph metrics.


`PortalsDocument` transfers a parsed book into an immutable, root-admitted owner. Explicit loading canonicalizes terminal controls without constructing screen rows. Stable block IDs are the original block index plus one; text anchors use canonical paragraph UTF-8 byte offsets, and image anchors use a logical vertical fraction. A provider reads bounded fragments, not a fully materialized layout. Span styles, code roles, internal targets and paragraph policies are translated into the public SDK contract.

`MixedDocumentView` performs word wrapping, preformatted LF/TAB handling, alignment, paragraph insets and spacing on the application-owned worker pool. Projection preserves canonical source coordinates through trimmed spaces, tab expansion and justification. Reader selects the cluster-first style policy when an authored span boundary splits a grapheme; reveal anchors still require a whole-grapheme boundary. A presentation change advances the source revision, while replacement of the actual book creates a different source identity. The legacy `Layout` implementation remains as a test/reference component; the production host does not construct its full-book rows.

Encoded images stay in `Document::resources`. The root-backed `ImageStore` charges each STB decoder allocation, reallocation overlap and the returned RGB owner before allocating it. The final RGB credit survives every escaping alias. Private image caches are bypassed on this path; the SDK owns retained render frames. A permanently invalid illustration receives a small same-kind raster placeholder and a dismissible warning; text-only mode exposes its alternative text. Allocation, capacity and cancellation failures remain errors rather than being classified as a damaged image. RGB-to-raster copying charges both live owners during the overlap. Format loader temporaries retain their separate input/expansion limits; the shared ledger is not a process RSS limit.

## Lazy fixed pages

`PageSource` retains the immutable logical page index and worker-side owning RGB contract. Opening a source may synchronously read metadata; native rendering, image decoding and crop scaling run only through SDK worker preparation. `createPortalsPage()` creates a cold `ImageViewportSource` for one page. A different page has a different SDK source identity, so a retained previous page cannot appear under a newly requested page number.

The provider admits a full decoded RGB owner against both the shared aggregate budget and the common `--cache-mib` decoded-page ledger. Old, cancelled and pending owners retain both credits until their pixels are destroyed. A visible crop receives a separate work reservation and is copied into the shared `RasterContext`; cropping does not discount the full original image. Native page-codec scratch and encoded source data retain their backend-specific format limits. No adjacent-page prefetch or application frame mailbox is introduced.

The SDK owns fit-page, fit-width, actual-size, zoom, pan, clipping and prepared viewport tiles. Reader owns the page index and page transitions. Row navigation pans inside a committed page; only a measured unchanged edge can cause a page transition. An upward transition restores the bottom of the previous page after that page's geometry is ready. Loading pages have no proven edge and cannot be skipped by queued wheel events. Explicit page commands remain independent.

One application-owned `BackgroundPool` outlives scene cleanup. Worker captures own their source state and never borrow widgets or UI controllers. Normal stop retires SDK delivery scopes before stopping and joining the pool; cooperative cancellation does not promise interruption of a blocked codec or OS call.

## Standalone plain text

The format dispatcher keeps the original two-argument `loadBook` API and adds explicit `LoadOptions` for text decoding and paragraph policy. `decodeText` owns the validated UTF-8 result, normalizes CRLF/lone CR, checks Unicode scalars/surrogate pairs and charges output before appending. Legacy encodings can be selected explicitly or detected conservatively; the complete input is validated, and undefined mappings and NUL fail instead of repairing a malformed book. TXT construction respects block and retained paragraph bounds; no source view escapes loading.

Reflow joins adjacent nonblank lines; literal mode preserves individual logical lines, indentation, tabs and empty lines, without a phantom final row after a line terminator. Encoding/paragraph choices belong to the session. TXT positions use separate store profiles for those choices, keeping separate decoding profiles and backward-readable position records. Changing the declared decoding or paragraph policy therefore cannot restore an incompatible TXT block index.

## Book text search

Reader uses the pinned Portals model-backed `FindBar`, with the same application-owned background pool as comic pages. No book I/O or text scan runs from painting. An immutable `ModelSnapshot<BookSearchRow>` owns a `shared_ptr<const Document>` and bounded paragraph descriptors. Each row derives its owning canonical text on demand through a thread-safe cache; source reads only borrow already-owned descriptors. Projection and snapshot destruction are safe on the final worker or UI owner thread. A pin may keep a replaced book alive until cancelled work retires.

`paragraphLayoutText()` is the shared canonical byte definition, separated from the legacy layout engine. It retains PRE line feeds/tabs and substitutes other terminal controls before assigning UTF-8 offsets. Search results already identify whole-grapheme canonical intervals. Reader publishes the selected interval as a presentation revision and reveals its typed starting anchor; the SDK maps that source interval through wrapping, tab expansion and justification. The immutable book and syntax roles remain unchanged.

The source uses stable block identities and monotonically newer model revisions. Book replacement clears the query and publishes an empty source. Selected callbacks require both the current FindBar identity and Reader book/source revision; stale worker completions cannot jump into another book. Escape explicitly clears the accepted query and overlay before restoring the opening anchor. Enter in the query editor commits the found position. Search limits bound logical source/query/result work, not transitive document RSS or all temporary allocations. Literal matching is case-sensitive, within one paragraph, without Unicode normalization or regex; image-only books have no searchable text.

## One terminal output owner

Portals owns application lifecycle, input decoding, focus, menus, frames, text painting, Canvas images and the native raster transport. Reader supplies book providers and domain commands; the production host does not link its former `MixedTerminal` decorator or call its SIXEL encoder. The old transport remains available to its focused regression tests.

`openPortalsTerminal()` negotiates SIXEL screen-origin support and graphics cell metrics through the native SDK, or supplies the explicit `--cell-size` override. The same terminal is the exclusive input/output owner for the application session. The shared `RasterContext` and writer geometry use the same domain identity. SDK preparation and output have explicit byte/work limits; SIXEL uses reduced palette colors rather than lossless image reproduction.

A native geometry-change result retires the old scene and terminal before negotiating a new session. The domain model preserves its book, typed reading mark, page preferences, contents/recents selection and path/search draft state. Stale work retains revoked SDK delivery scopes, never a new writer. The host does not disable geometry validation or inject a second reader of the input stream. A failed restoration remains an error rather than a reason to reopen automatically. The same rule applies if the viewport changes again while the next native session is negotiating: a pure geometry-change result with successful rollback restarts negotiation, while native, protocol and restoration failures retain their details and remain errors. The SDK does not return input already consumed by a failed native-open operation; a key pressed during that failed negotiation, including Quit, may need to be pressed again after the new frame appears.

Reader enables the SDK writer's synchronized-update envelope for each nonempty
cell-and-graphics transaction and gives the native terminal ownership of mode
2026 recovery. Native close joins pending output before cancelling an incomplete
sequence and resetting the mode. Both envelope markers count toward the output
limits; the writer commits only after the final marker is sent. Terminal support
and watchdog behavior determine visible presentation, so this is not an atomic
display guarantee. Reader does not modify the terminal's color palette.

Partial writes, uncertain output and terminal restoration are handled by the SDK transport. Reader never replays an uncertain transaction or sends competing clearing bytes. Terminal protocol completion does not prove that physical pixels were displayed; native transport tests and a user's visual check provide different evidence.

## Appearance and terminal colors

Reader requests the terminal's default foreground and background through the
existing native input owner once when each session opens. The optional color
observation has a bounded 100 ms wait and does not change the terminal palette.
Only a complete pair is retained. A missing pair selects the dark fallback in
`auto`; manual light and dark modes ignore the observed pair. Returning to auto
uses the retained session snapshot rather than issuing another query. A later
terminal theme change is not polled. The resolved palette adjusts the foreground
when needed for readable text and selection, and supplies both the Portals theme and document styles.

Document text, syntax and search colors belong to the owning
`PortalsDocumentPresentation` snapshot. A theme change advances the source
revision before rebinding the viewport and remaps the logical reading anchor;
workers retain the snapshot they were given. Palette replacement retires the
view's accepted old-color frame before painting; the reading area can be empty
while its asynchronous replacement is prepared. Ordinary scrolling keeps the
previous accepted frame. Page and illustration pixels are
not recolored. A session restart negotiates a fresh terminal-color snapshot
while the ReadingModel retains the selected theme mode and logical position.

## Reading state

`PositionStore` writes small per-book XML records. On Windows the default directory is `%LOCALAPPDATA%\Reader\positions`; Linux uses an absolute `$XDG_STATE_HOME/Reader/positions` or otherwise `$HOME/.local/state/Reader/positions`. `--state-dir` selects another directory and `--no-state` disables persistence. Windows and Linux default state stores are separate. Identity includes canonical book path, file size and modification time. A stale or malformed record is ignored; filesystem failures remain observable errors.

Version-3 text state adds an exact canonical paragraph byte mark. The provider validates its grapheme boundary before reveal. Version-1 and version-2 text records remain readable; their approximate block/fraction position is converted during explicit loading. Records without an exact text mark continue to use version 2. State also contains width, default alignment and image preference. Fixed-page records add a stable page ID, source manifest fingerprint, fit, zoom and pan. A changed manifest invalidates restoration; directory identity alone is insufficient. Version-1 text records remain readable. Explicit command-line preferences take precedence over restored preferences. Saves replace a temporary file atomically, avoiding a partially overwritten position record after an interrupted write.

`ThemePreferenceStore` stores the global theme mode separately as version-1
`preferences.xml` in the same state directory. A missing file leaves the default
`auto`; when no CLI override is supplied, malformed, unknown-version or
unreadable preferences produce a notice and fall back to `auto`. An explicit CLI
mode takes precedence for that session, and a later `F12` choice is persisted.
`--no-state` disables preference reads and writes alongside positions and history.
Replacement uses the same atomic state file writer as positions and recent books.

POSIX modes and file descriptor flags are restored on normal exit and handled setup failures. Abrupt process termination, including an unhandled signal or a terminal disconnect, can prevent restoration.

## Failure boundaries

`ReaderError` carries an owning message and a stable failure category: I/O, invalid document, unsupported format, unsupported DRM, resource limit or invalid image. Allocation failure remains `std::bad_alloc`. Resource limits constrain inputs and retained/expanded content, not total process RSS or all temporary allocations made by dependencies. The UI and CLI translate failures into a user-visible diagnostic and an exit status.

See [format contracts](formats.md), [developer checks](developers.md), and the public declarations in `include/reader` for the concrete interfaces.

The DOC and CHM readers use `checkedSlice` to validate offsets and lengths before
narrowing or borrowing bytes. `ParseBudget` checks each charge against the
remaining allowance before addition or multiplication. A failed charge leaves
the balance intact. Callers share a budget by reference for a single operation.
The unit depends on the caller, including expanded bytes and Markdown scan work.

The strict text decoder feeds standalone Markdown to an in-process C++ block
parser. It resolves definitions and feeds inline runs to a delimiter and bracket
parser. For each backtick run length the parser records the last possible closer. Separate scratch allocators bound live table and inline containers,
including reallocation. Temporary
strings and the final model have separate lifetimes. Event slices are valid
only during the synchronous sink call. The adapter owns styles, code language
labels, heading aliases, note links and all output text. Exceptions abort loading.
Deferred image URIs are resolved by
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

For vertical pans the SDK page provider can retain one immutable viewport
tile on the original raster budget. The worker copies overlapping rows into a
new buffer and resamples only the exposed strip. A new source, scale, crop
width, height or horizontal origin prevents reuse. Non-overlap and capacity
pressure use full sampling after releasing the old alias. The SDK serializes
sampling per source. A published tile is never overwritten.

Large opaque SIXEL fragments use the same palette and screen origin with
single-pass staging in the SDK scratch pool. If scratch space runs out, the
two-pass encoder uses the same work ledger. Work admission accounts for all
three possible passes. Memory and terminal output caps stay unchanged. Small
and color-keyed fragments use the exact-size path directly.

Both PDF engines share the Reader page index, DPI rounding, source stamp,
page IDs and fingerprint calculation. The optional [C++ PDF library](../libs/pdf/README.md)
owns its input and validates the whole page tree before publishing the document.
Content streams and nested forms produce ordered image placements, paths and
glyph runs. Glyphs share immutable font outlines across pages. Each render
owns its scratch storage. The library exposes UTF-8 text in content order,
while Reader continues to present fixed pages and local outline entries.
Reader supplies synchronous JPEG and Flate decoders through the existing image
and miniz libraries. Decoded samples and codec scratch are separate from the RGB
output admission. Only unsupported profiles at open can select PDFium in
`prefer-native` mode. No page is silently retried by another engine.

The default PDF source supplies already indexed page descriptors, title, geometry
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

## Keymap input routing

A session selects an explicit profile or explicit XML file, otherwise the state directory's `keymap.xml` when state is enabled. Help and inspection skip configuration loading. Reload uses the same source; a read or validation failure replaces the whole map with Standard and reports a notice. Keymap files are read-only to Reader.

The keymap dispatches global commands and context-specific reading or list navigation. Focused editors retain printable input, navigation and paste. The fixed F10 exit and reserved focus/cancel keys remain available independently of overrides. A pending multi-stroke sequence is cancelled on Escape and reset by non-key input, UI focus changes, book replacement, viewport changes and scene retirement; a mismatch is consumed. The timeout is evaluated on the next event, without a timer or delayed command. See the [keymap reference](usage.md#keymaps) for profiles, syntax and limits.

## Local library catalogue

`LibraryStore` owns a bounded SQLite catalogue on one worker. A stable database
UUID and never-reused publication ID are separate from locations and source IDs;
metadata and ISBN do not merge records. Scans only visit explicit non-overlapping
roots, do not follow nested symlinks, and mark unseen records missing only after
a complete scan. Same-path returns retain identity. An unconfirmed rename observed
by a scan still produces a separate record; metadata never silently joins books.

Managed reading positions use the catalogue UUID and publication ID within each
existing representation/encoding namespace. Direct-open documents outside the
catalogue retain path-based positions. Size and modification time remain content
version guards, not proof of identical bytes. Lazy migration preserves legacy XML;
conflicting legacy marks stop opening rather than autosaving a default position.
A per-identity OS lease serializes managed import and save across processes.

**Find file** explicitly replaces a missing registered single-file location. The
worker verifies the expected publication/path, missing source, matching size and
mtime, accessible destination and path ownership before committing under the
catalogue mutation lease. It preserves OPDS acquisition provenance and does not
move files, download, scan or add roots. The user confirms which file is the same
book; same title, ISBN or size alone never merges records. A destination already
indexed as another publication is rejected without changing either record.

Schema 4 retains at most 64 previous position paths per publication, within the
page payload budget. Aliases are migration hints only: current-path lookup never
uses them as publication identity. This makes lazy position migration restartable
after a catalogue commit; missing-path MRU repair is idempotently retried on the
next managed open. Existing files at an old path are not redirected by MRU repair unless they are the same physical file (for example a case-only rename).
The active document retains its live logical mark and confirmed location without
switching a subsequently opened document. MRU and positions remain separate atomic
stores; failure is reported and preserves their previous valid files. No durable
state is written by these features in a `--no-state` session.

`LibraryService` serializes scans and queries on one worker, keeps only the
latest requested query and delivers owning snapshots to the UI. UI edits schedule
queries after dispatch, not during painting. Queries may wait for a scan;
cancellation is cooperative and has no hard filesystem deadline. The default
query is limited to 100 results, with at most 200 and 4 MiB returned text, and
512 bytes of search input. The metadata reader applies bounded reads and falls
back on filename/format where extraction is unavailable; it does not validate
the complete archive CRC or treat bibliographic fields as trusted identity.
The Downloads surface uses `LibraryQuery::downloadedOnly`: the same literal-search/count/page SQL is restricted by `EXISTS` in the acquisition table, independently of saved catalogue bookmarks. The library worker observes regular-file availability only for locations in the returned bounded page before publishing a new immutable snapshot. `LibraryState::downloadedOnly` identifies that retained page's scope, so a pending scope change cannot paint ordinary library rows as downloads. These observations do not update stored scan results, initiate network operations or remove records. The UI reuses local opening and the on-demand card; its shared path inspector owns the selected path independently of the currently read document.

## OPDS 1.2 sources

The reader follows [OPDS Catalog 1.2](https://specs.opds.io/opds-1.2) and
[OpenSearch 1.1](https://github.com/dewitt/opensearch/blob/master/opensearch-1-1-draft-6.md).

`OpdsService` performs explicit network operations on an owned worker and
publishes owning snapshots to the UI; there is no network work in painting or
local folder scanning. The bounded Atom/OpenSearch parser preserves catalogue
entry identity, metadata and link relations separately from local paths. The
HTTP transport resolves references through Boost.URL. Beast parses HTTP over
an Asio connection for both schemes. For HTTPS the stream uses Schannel
through SSPI on Windows and Mbed TLS on Linux. Reader controls redirects, byte budgets and cancellation for both
paths. The transport validates HTTP(S) URLs and TLS, bounds redirects, time and bytes,
and cooperatively cancels; it never falls back to insecure TLS. A direct chosen
acquisition writes an exclusively created partial file, then publishes it under
an opaque local name before adding its source origin and metadata to the local
catalogue. Failed or cancelled downloads remove their own partial files only.
Source identity and local path remain separate; metadata does not imply identity.

Saved catalogue bookmarks use stable SQLite IDs independently of acquisition
provenance. The same worker performs offline add/update/remove operations, with
mutation leases and URL uniqueness checks. Removing or changing a bookmark never
rewrites downloaded publications or their origin URLs. Successful connections
only create absent URLs and preserve user-assigned names. Immutable manager
revisions and prepared selection identity guard row and toolbar actions while
new data waits for rendering; asynchronous saves never rebind the editing draft.

Only public OPDS 1.2 direct acquisition is implemented. OPDS 2.0, logins,
indirect purchases and DRM remain outside this stage. Download limits and parser
bounds protect allocation/work; they do not establish publication integrity or a
hard deadline for system DNS and filesystem calls.

## On-demand book details

`BookCardService` owns one lazy worker and request generations. It reads embedded
FB2/EPUB details or the selected immutable OPDS entry, fetching only its advertised
cover when requested. It performs no database mutation, ebook acquisition or
terminal work. The bounded plain-text description and encoded cover are transient;
local indexing remains metadata-only and SQLite schema v2 is unchanged. Before
accepting a request the service prepares an owning failure snapshot. Per-request
allocation/I/O errors preserve metadata and do not silently kill later requests.
Cancellation revokes pending work and releases the service's last snapshot.

The UI receives owning results through a scoped DATA publisher and rejects other
generations. The selected catalogue row must match its prepared book/page/revision;
the Open/Download action additionally matches the prepared card snapshot. Closing
the card cancels optional work and restores the list, without replacing the
reading document or writing MRU/positions. Text and cover use separate native
MixedDocument views. A successful late cover does not replace an unchanged text
source, preserving description scroll. Theme changes rebind the source presentation.

Reader sets a limit of 16 source consumers for its reading/card sources and
views, including replacement overlap; byte/page/work budgets retain their existing bounds. This
is headroom rather than an unconditional admission guarantee. Both hidden card
views reuse an admitted empty source on close. A cover admission failure reuses
that source while keeping text; text admission failure returns to the list.
No alternate compositor or output owner is introduced.

Local FB2 descriptions are admitted before DOM construction, with the metadata
byte bound, nesting64 and markup20000 caps. UTF-16/32 syntax recognition checks
the entire code unit. EPUB cover references resolve within the archive namespace;
normalized parent segments are allowed, root escapes and ambiguous separators
are rejected. OPDS chooses nonempty summary before content, without parsing the
unused candidate; whole-feed input/tree/retained budgets still apply.


## Progressive Reader chrome

Reading starts with a title, an always-visible Menu button carrying its active key binding, and a closed command catalog. Settings is an early entry in that same catalog; existing action references are reused by the settings controls.
Explicit commands reveal path input, search or navigation; Escape returns to a
visible surface. Library folder administration and OPDS bookmark editing are
separate, on-demand sections. Hidden sections retain drafts across ordinary
navigation and do no background work merely because controls were mounted.

Bookmark Save admission returns an operation ticket, independent of page revision.
The worker includes that ticket in busy and terminal success/failure snapshots.
Only the matching terminal ticket completes the current editor request; stale
errors do not dismiss a newer draft. Visibility/focus changes remain UI-owned,
and an accepted save may complete after navigation without stealing focus. Closing
an editor cancels its UI pending state, not an already accepted database write.

## Common file and directory chooser

Ctrl+O/Open mounts the public Portals file dialog in the root overlay host.
A separate fixed SELECT_DIRECTORY layer serves Library/Folders/Browse. Metadata
listing and selection checks use the existing host BackgroundExecutor; no nested
runner, dedicated thread or UI filesystem traversal is introduced. Results own
native paths. Sanitized labels are presentation only. Choosing a directory fills
the field; explicit Add folder remains responsible for catalogue mutation and scan.
The directory dialog also exposes Current folder for the directory being listed,
independently of the highlighted child.

Reader defers book opening and focus restoration until the modal closes. It also
preserves later commands in the same dispatch batch and restores only a visible
surface. A native geometry restart recreates an open chooser; its browsing draft
and selection are not persisted across that restart. Removing the old layer
cancels its metadata ticket and rejects late results.

PDF/comic source replacement explicitly preserves a last-good page only within
the same book generation and compatible geometry/domain. Changing books discards
it. Requested and committed page identities remain distinct for status/bookmarks.
The Reader raster profile enables opaque updates only for its qualified RGB332
encoder; transport checks do not prove physical terminal presentation.

Code blocks set paragraph rowBackground on the mixed source. Projection fills
logical rows, including wraps and explicit blank code lines, across content width.
Inline code and literal plain text keep their separate presentation policy.
Source text, anchors, paragraph spacing and focus gutter are unchanged.

Standalone TXT, Markdown and HTML use BOM and validated UTF-8 first, followed by
bounded statistical detection and complete strict conversion. `strict` retains the
BOM/UTF-8-only policy. An uncertain result raises TextEncodingError for modal retry;
explicit codecs include Windows, ISO, DOS, KOI8, Macintosh and East Asian families.
Ordinary valid UTF-8 takes precedence. Strong UTF-16/32 patterns without a BOM
are heuristic: if valid UTF-8 containing controls also admits a Unicode pattern,
the loader requests an explicit choice. A NUL-containing candidate must pass
complete strict Unicode conversion; otherwise the ordinary binary error remains.

`TextDetectionOptions` bounds the contiguous detector sample and minimum high-byte
evidence. The pinned [Compact Encoding Detection implementation](https://github.com/google/compact_enc_det/blob/d127078cedef9c6642cbe592dacdd2292b50bb19/compact_enc_det/compact_enc_det.cc)
supplies a reliability signal, not a probability or a correctness guarantee.
The build adapter omits its implicit HTML Latin-1 default only for hint-free
plain text; actual hints and statistical scoring are unchanged. Strict conversion
and a text-quality check cover the complete file after selection. Mixed legacy
encodings and short or overlapping byte mappings may still require manual choice.
Seven-bit ISO-2022-JP is explicit-only because valid ASCII has priority.

The effective codec and origin travel with the document. The book
loader removes this retry classification for other detected container formats.
Binary NUL, invalid settings and resource failures retain their ordinary errors.
The modal owns its native candidate, defers loading until after input dispatch,
and cancellation retains the current document. Each opening copies the session
load policy; an explicit choice never changes the next book's defaults. The old
document is saved with its active policy before the replacement commits, and
the replacement restores/saves its own encoding-specific bookmark profile. An
AUTO detected legacy codec shares the profile of that explicit codec; validated
UTF-8 and BOM retain the earlier AUTO profile. Alt+E requests a manual correction
without changing the default for later books.

## Shared text annotation design

The [Reader text annotation contract](text-annotations.md) defines consumer
obligations for the common Portals annotation boundary: revision-qualified owning
results, lossless semantic roles and projection through the existing text layout.
`annotateCodeRegion` produces the common immutable result while Reader retains
Lexilla, authored precedence and book language policy. The synchronous book pass
checks region mappings before projecting roles into existing spans. The common
Portals scanner and publication slot also support editable consumers without
adding another layout or output owner; TextArea integration is a separate consumer.

## Reading settings and appearance

Settings and Appearance are native modal layers in the existing overlay host.
Reader defers their transitions until the current modal has closed, confining
background reading and library input. Appearance opens after completed layout:
dismissing Settings invalidates host geometry, and the native selector requires
a current arranged host before opening. Settings uses the existing reading actions;
closing it restores the visible menu. Appearance uses the SDK theme-selection
transaction: preview changes SDK styling, while only a successful committed
choice updates the Reader model palette, document presentation and pending
preference write. Preview/cancel performs no preference write. Returning from
the SDK recovery-close path must retire the model transaction, not merely
replace its stylesheet. The unchanged F12 action still cycles the same modes.

A native geometry restart recreates an open settings/appearance layer after
layout. The Reader model retains only which modal to reopen, never a borrowed
widget or temporary preview. The new scene starts from the committed palette.


## Deferred source and book syntax

Standalone recognized source uses cold TextFileSource and DocumentView at every
size. Reader resolves filename/override metadata and dialect hints; Portals owns
the bounded decoder, local preview, full-source job and finite exact projections.
Original encoded source offsets remain separate from paragraph-relative canonical
UTF-8 offsets and eager book positions.

Book opening prepares code-language intent without lexing entire regions. The
mixed provider retains authored/published roles and requests finite shared previews
for deferred code paragraphs. CodeGroupSource exposes an existing immutable group
as canonical UTF-8 spans with one virtual LF between paragraphs. It neither joins
the book into a new string nor rereads its container. A four-entry syntax cache
keeps pending jobs independent of the visible fragment and retires completed entries
by LRU. The existing worker pool reserves interactive capacity beside the long job.
Completed source artifacts live in worker storage; UI copies own cancellation tokens
and finite availability epochs. No UI thread waits for lexing or source reads.

The syntax epoch advances presentation availability, not canonical content bytes.
Reflow restores the existing typed anchor. Source jobs end on source/profile/codec
replacement or final UI-owner retirement; terminal scene reopen does not cancel the
still-active book. Source-budget admission failures remain optional syntax limits.
These bounds cover additional highlighting storage: parsed book text and its normal
container limits remain unchanged.

Recognized interactive Python/shell transcripts retain the existing Reader
prompt/output presentation. A worker classifies their complete finite group through
the shared Portals-backed annotation adapter, masking transcript output only in its
private same-byte-length lexer view. The immutable annotation artifact is sealed
before publication and checked again before projection; UI owners retain no snapshot.
This compatibility path retains the existing 128 KiB group limit. A truncated
whitespace/banner/prompt probe is inconclusive, and an oversized/inconclusive
transcript receives a typed readable fallback rather than raw-code EXACT.
Ordinary source-code groups keep the scalable source backend. Book admission keeps
its existing control-byte policy (preformatted LF/TAB preserved, CR mapped to space);
standalone literal source decoding remains a separate original-byte path.

## Optional native Markdown graphics

The canonical document keeps math and mermaid fences as preformatted Paragraphs.
The worker adapter prepares owning drawing scenes only for demanded blocks;
Reader math/diagram semantics stay separate from Portals fonts, drawing and
SIXEL transport. No new Block variant, temporary PNG or renderer process is used.
Font/scene credits and output pixels share the document SourceBudget.

An explicit generated-image mark distinguishes image fractions from paragraph
bytes in source round trips, history and persisted state (version 5). Legacy
state versions 1–4 remain readable. A source view stores original-file bytes
and cannot simultaneously carry that graphic mark. Worker resolution proves the
current visual kind; unsupported layouts remain text. Unknown off-screen kinds
never appear as proven navigation context.

The optional `reader_math` library parses a bounded tree of rows, glyphs, fractions
and script pairs. The validator uses the same grammar without allocating a tree.
Preparation admits node storage before allocation, measures child ink relative to
its baseline, and emits copied glyphs and fraction bars into one owning scene.
Fraction arguments and scripts use smaller measured glyphs, with a minimum
4-pixel font height. Limits bound input bytes, nodes, nesting and output geometry;
no partially prepared scene is published. Unsupported or invalid notation keeps
the existing readable-source fallback. Portals provides font metrics and drawing
primitives; it does not interpret mathematical syntax.

A prescript is an owning-tree wrapper around a required base and two optional
left index rows. Empty left arguments use an absent-child index, not an empty
text glyph. Left/right pairs share the same measured vertical-placement logic;
the left column is right-aligned by ink bounds and shifts the base once. Ordinary
right indices wrap the complete prescript atom, retaining the same baseline.

Integral operators use an axis-centered native contour and side limits positioned
at the sign's upper/lower ends. Infinity uses a separate native contour; both
use conservative stroke-expanded bounds, fixed sampling and the existing scene
command budget. These are math-extension shapes, not glyph substitution through
a different font. Explicit thin spaces are zero-ink nodes with a measured advance.
Their presence does not end unary-operand intent. All shapes enter the same
owned scene and existing SIXEL raster path as measured text and fraction bars.

## Optional sampled plot extension

`reader_plots` owns sampled-data layout and the first finite function frontend.
The generic API accepts synchronous borrowed point spans and label views, validates
finite ordered data and axes, then copies drawing commands/text into an owning
scene. It retains no point or caption view. Function sampling scratch, tick
scratch and command storage are admitted before use on the same SourceBudget.
Shading interpolates normalized positions with `std::lerp`; it never extrapolates
past supplied data. Fixed point, width, label and tick bounds keep preparation
finite. Source builds omit this library and its tests when the feature is OFF.

Reader recognizes an experimental `plot` fence only when enabled, supplies
theme colors/viewport and reuses native-block preparation, revision, anchors,
image fractions and transport. Portals needs no plot-specific changes.

The optional `reader_plot_math` adapter combines owning math and sampled-plot
scenes only when both features are enabled. The generic `reader_plots` target
remains independent. Raster composition uses one caller-supplied RasterContext
and root budget for both source rasters and the final sealed RGB24 image.

Native function plots use the independent fixed-capacity `reader_expression`
compiler/evaluator. Conservative interval checks produce explicit sampled-data
segment breaks, so the plot renderer does not connect lines or area fill through
unproven domain intervals. The frontend owns expressions; there are no runtime
script callbacks, user-defined functions or external engines.

### Registered book file operations

**Rename** changes one filename while preserving its extension; **Move** chooses
an existing destination directory and keeps the filename. Both are explicit
regular-file operations on registered publications; Windows also supports
Move between filesystem volumes. No-state sessions
cannot start them because recovery requires a durable catalogue. The destination
is never overwritten; a file, symlink or other publication already occupying it
is a conflict. Roots are not implicitly added and acquisition provenance is not
rewritten. Moving outside a scan root retains an explicit catalogue location.

A single bounded schema-5 journal row records the publication, expected paths,
size/mtime and native volume/file identity in a FULL-synchronous SQLite transaction
before any book filesystem mutation. Within a volume, catalogue update and
journal completion commit together after the native no-replace rename and file
identity check. Scans/imports use the same mutation lease and resolve pending
operations before observing paths. Same-volume recovery aborts an unstarted
operation when the original is intact and the target absent, or commits a target
proved to be the original file; ambiguity preserves files and reports an error. A post-rename database/synchronization error keeps the journal and
stops the worker rather than claiming that the old path is safe to reopen.

For another Windows volume, the journal also records the copy phase, private
temporary path and separately persisted native ownership identity. The source
remains held while bounded chunks are copied, its exact modification time is
preserved and all bytes are compared again. Only a durably verified copy may be
published with a no-replace rename. The catalogue transaction switches the
location while retaining a cleanup journal; only then may the original be deleted
through its held verified identity. Cleanup recovery compares both copies again
before source deletion. Missing or altered targets preserve the original and
journal; foreign files are never removed by pathname guesswork. Copy and compare
loops observe worker stop requests between chunks before publication. Once
published, the durable phase determines completion or later recovery. POSIX
cross-volume moves are refused until an equivalent safe deletion contract exists.

For an active book the UI first saves an accepted mark against the retained
size/mtime of the loaded version; a changed source is refused before overwriting
its existing mark. It then retires text, source, search, table and image bindings.
A separate completed-retirement acknowledgement precedes worker admission. Native sharing errors remain explicit failures; Reader
does not stop other processes or blindly retry filesystem mutations. The book is
reopened with its codec, representation and exact Markdown return mark only if
the user has not requested/opened another document. This internal reopen does
not record a new MRU event. UI operation intent and completion survive a scene
resize without retaining scene nodes on the catalogue worker.

Windows uses a held source handle, native file IDs and SetFileInformationByHandle
with replacement disabled. File flushing requires write access, so read-only or
write-denied sources may be refused before journalling. POSIX uses native atomic
no-replace rename and detects identity changes afterward; it cannot prevent an
uncooperative source-entry replacement between a pathname check and the syscall.
The current native/UI qualification covers Windows; equivalent hostile-source
protection is not claimed for POSIX.

The Windows no-replace and absolute-name form follows
[FILE_RENAME_INFO](https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-file_rename_info);
write-access requirements for synchronization follow
[FlushFileBuffers](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-flushfilebuffers).
Ordinary ancestor directory handles are retained until completion as well as the
source file handle. Admission rejects paths that contain an observed reparse point.
Cross-volume timestamp preservation follows
[SetFileTime](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-setfiletime),
with exact readback because filesystem timestamp precision can differ. Held-source
cleanup uses
[FILE_DISPOSITION_INFO](https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-file_disposition_info).
These guarantees do not establish universal power-loss behavior on every storage
device; unresolved recovery preserves data instead of guessing.


The first cross-volume implementation admits only the unnamed data stream.
Additional named streams are refused before copying and source deletion rather
than discarded. See [NTFS file streams](https://learn.microsoft.com/en-us/windows/win32/fileio/file-streams).

Catalogue and OPDS workers pass their stop token to startup recovery. The initial
managed-position lookup for a direct command-line book remains synchronous before
the scene exists; resolving a pending operation there may delay initial display.
It never bypasses recovery or saves a default mark over unresolved state.

## FB2 block addressing and authored separators

FB2 layout revision one retains metadata covers and explicit empty-line elements.
A blank separator is an empty ordinary paragraph, so it inherits the reading paper
rather than code-block shading. The parser records the exact old-to-new index map
for every previously emitted body/note paragraph and illustration. Synthetic cover
and separator blocks do not acquire legacy addresses. Cover insertion adjusts both
that map and authored navigation anchors before the owning document is published.

Position XML version six records the parser revision and coordinate kind. Restored
FB2 marks are migrated before clamping or byte-boundary lookup; already-current
marks are not shifted again. Unsupported or malformed versioned marks are preserved
without autosaving a default position over them. Other formats retain their existing
addressing revision and position schemas.

## Named reading bookmarks

`BookmarkStore` is a bounded, UI-independent component in `reader_positions`.
An owning `BookmarkBook` carries the loaded source's size/mtime and, when resolved,
the exact catalogue/publication identity. Catalogue resolution uses the existing
library worker before mutation; the request owns its path, book generation and
captured mark. Stale completions cannot write to another book. A modal stores stable
bookmark IDs, never row indices as mutation identities. Its jump callback queues
an owning intent; source replacement happens after dispatch, outside widget borrows.

`BookmarkPresentation` distinguishes reading, source and table views with typed
encoding/text policies. `ReadingPosition` retains existing versioned text/source/
page coordinates; table marks additionally use logical record/column. The existing
bounded CSV worker admits seeks, and explicit selection reveal survives prepared
frames and scene replacement. Capturing a mark requires accepted presentation,
not speculative page/source/window targets. Excerpts use bounded in-memory text;
bookmark operations do not read or hash whole books.

The global XML store limits books, aliases, marks per book, total marks, UTF-8 title/
excerpt bytes and state bytes. Every mutation takes a nonblocking OS sidecar lease,
reloads current state, checks the loaded source version and atomically replaces the
state file. IDs monotonically increase, including after deletion of the last mark.
Malformed/unknown state is rejected without reset. Managed aliases are explicit
migration provenance, not path-based routing to a different managed publication;
ambiguous independent state remains preserved with a visible conflict. File stats
are version checks, not a lock on subsequent source changes or an authenticity check.

`position_codec` and `state_lease` share the established position format and OS
lease implementation with `PositionStore`. Named marks use a stricter wrapper to
reject coordinate/version combinations that could lose data on reserialization;
legacy last-position compatibility remains unchanged.
