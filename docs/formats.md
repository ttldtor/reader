# Formats and limits

CSV/TSV use a dedicated bounded interactive table path. See
[CSV and TSV tables](delimited-tables.md) for encodings, record/column navigation,
full-cell details and memory limits. This path does not construct an eager text
`Document`; whole-document `--inspect` extraction is not provided for tables.
**View as text** provides ordinary bounded literal viewing without interpreting
table quotes or delimiters; **View as table** restores the parsed presentation.

Reader recognizes strong file signatures and ZIP package markers before using an extension hint for ambiguous text formats. It performs no network fetches, archive extraction to disk or external ebook conversion. Container success does not imply browser-level rendering fidelity.

## Support matrix

| Container | Text and pictures | Contents and internal links | Boundaries |
| --- | --- | --- | --- |
| `.txt` / `.text` | Strict UTF-8 or BOM UTF-16 by default; explicit UTF-16LE/BE, Windows-1251/1252. Reflow paragraphs or literal line/space/tab preservation. | No inferred contents or links; normal reading, search and per-policy bookmarks. | No encoding heuristic or replacement of malformed text. Undefined legacy bytes and NUL input fail. Decoded expansion, blocks and `maxTextParagraphBytes` (default 1 MiB) are bounded; independent renderer/search limits remain. |
| `.md` / `.markdown` | Built-in C++ parser with decoded UTF-8, emphasis, code fences with language, lists/tasks, readable table rows and relative raster images. | Heading contents/fragment aliases; footnotes with return links. | Raw HTML is literal; remote images use alt text, external/cross-document links are inactive. No browser/CSS or full GitHub-slug promise. |
| `.html` / `.htm` | Tolerant native HTML, shared semantic/code extraction, bounded local raster/CSS. Strict shared text decoder with explicit encoding override. | Headings as contents; same-document fragments/notes. | No meta-charset sniffing, browser/scripts/fonts/remote resources or cross-document navigation. `<base>` is ignored. |
| `.xhtml` | Namespace-aware native XML using the existing XHTML parser and its encoding/BOM rules. | Same heading/fragment semantics. | Malformed XML fails without HTML fallback; `--encoding` does not override XML encoding. Local asset policy matches HTML. |
| `.chm` | Native ITSF v2/v3 reader; uncompressed section 0 and LZX-compressed section 1; HTML topics, local raster images and the supported CSS/code subset. | Authored `.hhc` hierarchy, otherwise heading fallback; internal HTML links. | UTF-8, BOM UTF-16, Windows-1251/1252 only; other code pages fail. No scripts, ActiveX, remote resources, external converter, binary navigation rendering or exact browser/Windows Help layout. |
| `.doc` | Native CFB/Word 97–2003 binary parser for supported Word document dialects; UTF-16 and the exact MS-DOC compressed-Unicode form, formatting, styles, notes, links, raster pictures and readable table text. | Heading contents, bookmarks, internal links, automatic footnote/endnote references and return links. Custom-marker notes are retained as text. | Older dialects, encrypted/obfuscated files, exact page/font layout, macros, OLE, active fields and external resource fetching are unsupported. Floating/vector/TIFF drawings use caption fallback. |
| `.docx` | Native ZIP/WordprocessingML body/runs/styles, alignment and embedded raster images. | Heading contents, bookmarks, referenced footnotes/endnotes and return links. | Bounded basic inheritance; readable list/table fallback. No Word page/font fidelity, OLE/macros/external resources/vector rendering. Package XML encoding rules apply. |
| `.fb2` | Namespace-aware XML; paragraphs, titles, emphasis, alignment attributes, embedded covers/body images and explicit empty-line separators. | Section/title hierarchy; `id` anchors and internal `a` links. The first unnamed or `main` body precedes named `notes` bodies. | Missing body images fail with a descriptive error; missing or external metadata covers are skipped. Other named bodies are not treated as the main reading stream. |
| `.fb2.zip` / `.zip` | One FB2 member, read in memory through standalone miniz. | Same document semantics as FB2. | Exactly one `.fb2` member is required. Encrypted archives, unsafe/ambiguous member names and failed CRC checks are rejected. |
| `.epub` | Package/container metadata and linear spine order; XHTML parsed as XML with pugixml; actual HTML parsed with Lexbor; referenced local encoded images. | EPUB nav document, otherwise NCX, otherwise headings. Canonical member-path/fragment anchors; local HTML note documents can be loaded after the main spine. | Only the bounded paragraph/code/whitespace CSS subset below is interpreted; scripts, remote resources and encrypted resources are unsupported. Encryption metadata also causes obfuscated resources to be rejected conservatively. |
| `.mobi` / `.azw` / `.azw3` | Unencrypted MOBI6 and KF8; UTF-8/Windows-1252 text; uncompressed, PalmDOC and HUFF/CDIC records; encoded images. | MOBI6 filepos/ID links and NCX; KF8 SKEL/FRAG sections, Kindle position links, NCX and guide. Canonical section/fragment anchors; headings provide a fallback. | Combined MOBI6/KF8 selects KF8. DRM, KFX, custom font rendering and general CSS are unsupported. |
| `.pdf` | Native fixed-page raster rendering of text, fonts, vector artwork and embedded images through PDFium. | Usable authored PDF outline entries target pages; a page list is the fallback. | Unencrypted local files only. No text reflow/search/selection, syntax highlighting, active page links, password UI, JavaScript, XFA or DRM removal. Pixel rendering is lazy; metadata/geometry indexing is eager. |
| `.djvu` / `.djv` | Native C++ fixed-page raster decoding of single-page DJVU/PM44/BM44 files and bundled DJVM documents. Page geometry, INFO rotation/gamma, grayscale/color/compound composition and shared in-bundle INCL dictionaries are handled. Raster decoding is lazy; bounded compressed input and metadata indexing are eager. | Authored NAVM outline targeting local pages; otherwise a page list. | No indirect external-component files or SecureDjVu. Smmr (G4), BGjp and FGjp codecs are unsupported. No DjVu text extraction, reflow, search, OCR or active page links. `--djvu-subsample` accepts `auto` or 1–16, default `auto`; auto fits the decoded-pixel limit and explicit 1 requests full resolution. |

CBZ/ZIP, CBR/RAR and CB7/7z archives and image folders use a separate fixed-page path. They index PNG, JPG/JPEG, GIF and BMP members/files, sort digit runs naturally and decode only explicitly requested pages. Nested folder traversal rejects symlinks/reparse points; archive member traversal, encrypted pages, duplicate case-folded names, corrupt data and CRC failures are rejected. No archive member is extracted to disk. Names are compared with ASCII case folding; Unicode normalization is not implemented. GIF decoding displays one static image, not animation.

DjVu signatures (`AT&T FORM` with DJVU, DJVM, PM44 or BM44 root) take precedence over a wrong extension; `.djvu` and `.djv` are fallback hints. The compressed source is read into an owning whole-file snapshot up to 256 MiB by default. Metadata has an 8 MiB logical bound, with up to 100,000 pages and 100,000 outline nodes by default. Each render strictly caps decoder element and backing storage at 256 MiB. Allocator bookkeeping, including debug STL proxy allocations, is outside this cap but is included in private used/peak accounting and released with the render context. Decode work is limited to 512 MiB units and native source planes to 64 million pixels. The final RGB output is admitted before allocation and is separate from source and decoder storage. Automatic subsampling picks an integer factor up to 16 to fit the output pixel cap and fails if none fits; explicit factors are 1–16. These limits do not cap process RSS. Source size/time stamps detect ordinary changes but are not cryptographic identity. Reader includes its native C++ decoder and needs no Rust runtime or external converter. `--inspect` reports title, contents and selected source subsample without rendering page rasters.

CFB stream data must fit the physical input. Missing unused padding after a complete final stream payload is tolerated; missing declared payload bytes or partial metadata sectors are rejected. DOC preserves declared symbol code points, including private-use values, but does not supply legacy symbol-font glyph mapping.

The text-book layout is monospaced rather than fixed-page. Font files, arbitrary CSS, floating illustrations, scripted content and publisher typography are not reproduced. Semantic bold/italic and supported paragraph alignment survive extraction. A real hyperlink (`a` with `href`) remains underlined; an anchor with only `id`, or an empty `href`, does not gain underline. Authored underline is preserved. Document alignment attributes override the reader's default where available.

HTML `pre` content preserves line feeds, blank lines, indentation and tabs; tabs advance to four-column logical stops. Wrapping follows grapheme boundaries. Code blocks receive a background; inline `code` and legacy `tt` text use the same Nord foreground/background contrast. `tt` retains ordinary whitespace rules unless it is inside `pre`; it does not identify a preformatted code block. This preserves an authored monospace distinction in a terminal where all prose is already monospaced. The [HTML rendering rules](https://html.spec.whatwg.org/multipage/rendering.html#phrasing-content-3) group `code` and `tt` under the same monospace font. Reader recognizes supported semantic token classes and code-language hints; it does not implement arbitrary syntax-highlighting CSS.

## EPUB XHTML and HTML

The manifest media type selects parsing: `application/xhtml+xml` uses an XML tree, while `text/html` uses the existing tolerant HTML parser. A malformed declared XHTML document reports `INVALID_DOCUMENT`; it is not silently reinterpreted as HTML. Empty XML elements such as `<code/>`, `<span/>` and `<em/>` remain empty, so their styles do not leak into subsequent prose.

Default and prefixed XHTML namespaces are recognized by URI. Foreign `code` or `title` elements do not acquire XHTML code or heading semantics. Namespace-less legacy `html` documents are accepted explicitly; this is compatibility support, not a claim that they conform to modern EPUB XHTML requirements. Local raster references inside SVG `image` wrappers are retained, including namespace aliases for XLink; vector SVG rendering is not provided.

Numeric/predefined XML references and known HTML character references such as `&nbsp;` are decoded once. Escaped literal references remain literal (`&amp;nbsp;` becomes the text `&nbsp;`); CDATA is not entity-decoded. Unknown/custom DTD entities, invalid scalar references and undeclared prefixes report errors. External DTDs are not downloaded or expanded. These are practical input checks, not full XML/DTD/schema validation.

XML and HTML trees share semantic traversal for paragraphs, emphasis, PRE whitespace, code-language/token hints, canonical anchors, note links and images. No XML-to-HTML serialization/reparse step is involved. Decoded text/attribute bytes reserve the aggregate expanded-content budget before image callbacks read additional resources. Parser allocations and total RSS remain outside that logical-content limit.

## Native MOBI core

The independent [MOBI core](../libs/mobi/README.md) reconstructs owning UTF-8 HTML,
encoded resources and navigation in memory. Reader converts those sections through
the shared markup-to-document traversal used by EPUB; MOBI input retains tolerant HTML parsing. It retains image resources for lazy decoding;
font resources do not change the terminal font. FONT wrappers remain encoded in the
core result and are not inflated or deobfuscated. CSS flow ranges are validated, but
their presentation is not applied. MOBI parsing is eager; it is separate from the
lazy comic page model. An image reference with no matching resource fails with an
image diagnostic; Reader does not guess a replacement from unrelated records.

Core limits additionally bound records, index entries, metadata, recursion and work.
Expanded-byte charges include decompressed/staged text, UTF-8 output, resources and
markup edits. These aggregate charges can exceed the final book size; increasing a
Reader input limit does not remove the independent metadata/work limits. Malformed
indices fail rather than falling back to reading unreconstructed KF8 fragments.
A flat version-8 container is accepted only when both SKEL and FRAG fields explicitly
mark their indices absent, its content is recognizable HTML and it does not
declare multiple flows. Explicit multi-flow content requires structural KF8
reconstruction; an invalid declaration does not fall back to flat HTML.

## Code presentation

`--syntax auto` first uses author language hints (`data-code-language`,
`data-language`, `data-lang`, `language-*`/`lang-*` classes) and supported author
token classes such as Pygments and highlight.js roles. Where a region has no
author language, `--code-language ID` supplies a fallback; otherwise bounded
heading/content evidence selects a language or a conservative family. A single
language in the book title is weaker context for plausible source fragments; it
does not turn ordinary prose into code. Recognizable transcript/format structure
takes precedence over title context. Ordinary short captions such as `r-` or `null`, and incidental words such as
`registry` in a section heading, do not establish a persistent language context, while actual headings and
explicit labels such as `Language: R` remain usable. Unknown
and ambiguous input can remain plain. Catalogue size includes lexer modes,
formats and fallback families; it is not a guarantee of accurate identification
of every short fragment. List the exact built-in identifiers with
`reader --list-code-languages`.

`pre` and supported program-listing containers identify explicit regions.
A paragraph beginning with `tt`/`code` and containing multiple `br` elements is
only a candidate: content evidence must confirm it before lexical inference.
An inline `tt` in prose does not turn its enclosing paragraph into code. This
permits legacy multi-line listings with incomplete font boundaries to be
recognized while keeping nearby prose separate. It cannot recover every
publisher's missing block boundary.

Recognized Python REPL transcripts distinguish `>>>`/`...` prompts, source input
and output, including numeric publisher callouts. Input is lexed as Python;
output is kept separate so its contents cannot select another language or start
a source string/comment. Ordinary Python strings containing prompt-like text are
not transcripts. Windows command prompts use a command profile rather than the
book language; mixed commands and unified diffs retain prompt roles while diff
headers, additions and removals receive separate roles. These rules do not claim
to recognize every interactive shell dialect.

Supported publisher conventions also include registered language prefixes such
as `d_code`, `d_keyword`, `d_string` and `d_comment`. Language and token prefixes
apply within existing code regions; a similarly named class in ordinary prose
does not create a code block. General publisher CSS remains unsupported.

Publisher paragraph CSS retains `text-indent`, `margin-top`, `margin-bottom`
and the vertical parts of `margin`, using the same bounded selector/cascade path
as code presentation below. First-line indentation inherits; margins do not.
Adjacent markup paragraph margins collapse to their maximum, and illustrations
interrupt this collapse. Explicit zero values reset authored values. Negative
first-line indents are supported; negative margins, `auto`, percentage vertical
margins, `calc()`, `hanging` and `each-line` are outside this subset.

This is terminal reflow rather than browser measurement. Horizontal percentages
become viewport fractions; `em`/`rem`, `ch`, `px` and `pt` use a nominal 90-cell
reference line (45 em, two cells per em, 16 px or 12 pt per em). Vertical lengths
use one nominal row per em. Authored font-size changes are not evaluated. Native
layout rounds/caps spacing and clamps indentation to keep narrow views readable.
The conversion preserves paragraph distinctions while adapting to reading width;
it does not reproduce physical browser pixels or the full CSS box model. Inline span margins and font-size-dependent shaped poetry are not reproduced; existing text and explicit line-break extraction remain unchanged.

Publisher code extraction also recognizes a deliberately small CSS subset. EPUB
loads referenced manifest `text/css` members and embedded styles, while HTML/MOBI
can use embedded styles and `style` attributes. No network resources, imported
stylesheets or fonts are fetched. Simple type, ID and class compounds, comma
lists, specificity, source order and `!important` are supported. Type names are
ASCII-insensitive in HTML and exact in XHTML; class/ID names remain exact.
Unsupported selectors (including combinators, pseudo/attribute/namespace forms)
and at-rules are ignored as complete selectors/rules, not broadened. Disabled,
alternate, non-CSS and unsupported-media sheets are skipped.

`white-space: normal`, `pre` and `pre-wrap` apply to block contexts and inherit
through the shared traversal. Inline-element whitespace overrides are not
represented. Semantic `pre` always preserves its source, and CSS cannot erase
heading metadata. A generic monospace family is a weak inherited hint: a block
also needs bounded, strong source evidence before becoming a code candidate.
Monospace confirmation scans at most 16 KiB per block and 4 MiB of source per
parsed document. Custom fonts are not rendered. Ordinary monospace prose stays prose. Malformed
or over-budget optional CSS falls back to semantic markup; allocation failures
and archive-path/CRC failures remain errors. Unavailable optional sheets can be
ignored. CSS work is evaluated before publishing styled paragraphs.

For an unambiguous Ruby book title, completed `class`, `module` and `def` ranges
in neighboring source paragraphs may form code candidates before whitespace is
collapsed. Prose, headings, images and links interrupt inference. Quoted/comment
`end` tokens do not close definitions. The heuristic preserves source bytes and
indentation rather than repairing code. It has finite range/work bounds (16 KiB,
96 paragraphs and 256 logical lines per range; 4 MiB probe work and 128K node
visits per parsed document), and unsupported Ruby grammar can remain plain. It
does not certify every unmarked example or normalize confusable identifiers.

`--syntax author` uses supported source-token annotations without language
inference. `--syntax off` disables syntax token colors; existing emphasis,
inline code contrast and preformatted whitespace still apply. Highlighting
preserves source characters, links, anchors and block indices. The theme supplies
colors for lexical roles rather than reproducing arbitrary author CSS colors.
The native lexer has no terminal or editor window dependency.

Language identifiers longer than 128 bytes are ignored before copying. Optional
language metadata is stored only on code regions. Inference examines at most
16 KiB per region by default. The synchronous highlightCode API limits lexical
processing to 128 KiB per region and retains supported author annotations when
that bound is exceeded. The GUI instead prepares language intent and requests
bounded previews with automatic full-group refinement through Portals; it does not
raise this eager annotation limit. Markdown fences and retained FB2 code groups
share the same engine as standalone source. This bounds additional syntax memory,
not the owning parsed book or its container-loading limits. An aggregate limit of 250,000 output token runs bounds highlighting fragmentation;
regions that cannot fit retain author presentation. Staged run structures, text
and copied link bytes also have a 32 MiB aggregate charge; this excludes the
original book, allocator overhead and total process RSS. These are configurable
`SyntaxOptions` API bounds, not file-format limits. Code language and effective token annotations own their data.

Internal fragment navigation first checks the exact authored ID, then performs
one percent-decoding pass against the completed book-local anchor map. Literal
or incomplete percent escapes remain literal; IDs themselves are never decoded.
This preserves anchors such as `ix_arithmetic.%` and distinguishes `%41` from
`A` when both IDs exist. A decoded control-character fragment without an exact
safe ID match becomes inactive while its visible text remains. Local file paths
retain strict percent-escape, control-character and archive-containment checks.
See the [URL percent-decoding algorithm](https://url.spec.whatwg.org/#percent-decode)
and [HTML fragment lookup](https://html.spec.whatwg.org/multipage/browsing-the-web.html#find-a-potential-indicated-element).

Malformed optional MOBI6 `filepos` links preserve their visible text. An unusable
position is removed; a single authored `href` can supply a fallback. Ambiguous
legacy duplicates are inactive. Resource indices, structural navigation,
container bounds and decoding budgets remain strict.

## Images

The document retains owning encoded image bytes and media types. The renderer uses `stb_image` for raster decoding; PNG, JPEG, GIF and BMP are the common intended inputs. Animation, SVG/vector rendering, audio and video are not implemented. An unsupported or corrupt referenced image can produce an image error when its dimensions or pixels are requested; retaining a resource does not prove it can be decoded.

SIXEL output requires a terminal that implements the protocol and suitable pixel cell geometry. `--no-images` enables text-only reading. A resource URI is resolved within its book: percent escapes are decoded, relative paths are normalized, and attempts to leave the archive or fetch an external image are rejected.

## Contents and notes

An explicit EPUB nav/NCX or MOBI navigation caption is preserved rather than replaced with the visible chapter heading. Nested entries retain depth. When no usable explicit navigation exists, extracted headings provide fallback entries. FB2 sections supply their title hierarchy. A book without either navigation or headings is allowed to have no contents entries.

Internal links refer to canonical keys in `Document::anchors`, whose values identify source blocks. FB2 uses fragment keys such as `#note-one`; EPUB uses keys such as `OPS/notes.xhtml#note-one`; MOBI uses normalized section keys such as `sections/1.xhtml#note-one`. External hyperlinks do not launch another application.

Named FB2 note bodies are appended after the entire main body. EPUB can append locally linked HTML note documents outside the linear spine. This makes notes reachable without placing them before the main text. A target inside a paragraph jumps to that source block; Reader does not promise character-exact scrolling within a block. Invalid contents targets are omitted from the navigation list.

Lisp, Scheme and the Lisp-family fallback project the native legacy lexer's numeric styles into the same token roles as named-style lexers. Ebook U+00A0 and U+202F separators are treated as whitespace in a private, equal-byte-length detector/lexer view; the authored UTF-8 text and layout spacing remain unchanged.

## Default resource limits

The `Limits` API contains explicit limits; these are application limits rather than ebook-format maxima.

| Limit | Default |
| --- | ---: |
| Input file | 64 MiB |
| Aggregate expanded content | 128 MiB |
| One encoded image | 16 MiB |
| Decoded image pixels | 16,777,216 |
| Logical blocks | 500,000 |
| Layout rows | 1,000,000 |
| CSS input per parsed document; unique cached stylesheet bytes per book | 4 MiB |
| CSS rules/selector alternatives per document | 4,096 |
| One CSS selector/prelude | 512 bytes |
| CSS parser/matcher work per document | 4,194,304 steps |
| Stylesheet inputs per document; unique cached book sheets | 64 |

A zero style-specific limit disables optional CSS without disabling semantic
markup or Ruby paragraph inference. Style limits are configurable `Limits` API
fields, not CLI parameters. CSS node maps are also capped by `maxBlocks`.
Stylesheet reads consume the existing aggregate expansion allowance; cached
external sheet bytes are charged once, while inline CSS is already charged with
its source document. Style caches and parser scratch are not a process-RSS cap.

CHM limits separately cap entries, index bytes and cumulative container/LZX/book work; see [Compiled HTML Help](#compiled-html-help-chm). The binary Word reader separately limits the CFB directory to 100,000 entries and parser work to 8 Mi events by default. Temporary stream copies are bounded separately from process RSS. ZIP directory sizes are checked before member decompression. Image dimensions are checked before full raster decoding. FB2 decoded resources and repeated EPUB content visits consume the expanded-content budget. Anchor and contents counts are also bounded. Deep XML/HTML/navigation traversal is limited to 256 levels.

These limits do not cap total process memory: parser structures, decoded pixels, image caches, layout rows and terminal output coexist. The image cache and terminal transaction also have their own bounds. A limit violation reports `LIMIT_EXCEEDED`; no partial `Document` is returned.

### Comic-specific bounds

| Limit | Default |
| --- | ---: |
| CBZ file length | 16 GiB |
| Index entries / folder files | 100,000 |
| Index metadata charge | 64 MiB |
| One encoded page (`--page-mib`) | 32 MiB |
| Decoded page pixels | 16,777,216 |
| Source-RGB reservation and retained owners (`--cache-mib`) | 128 MiB |
| Ready page cache | Up to 3 pages |
| Scaled logical dimension | 131,072 pixels |
| Zoom multiplier of the fit scale | 25–800% |

The index is eager metadata; page bytes and decoding are lazy. The metadata cap charges indexed names and native paths and bounds miniz archive-operation allocations; it is not a process-RSS cap. RGB reservations are charged before decode and stay charged while any external pixel owner survives eviction. Encoded bytes, decoder scratch, crop buffers, terminal tiles, parser structures and allocator overhead are separate. A page can fail to load if its RGB footprint exceeds the configured budget or old retained owners occupy it. Retries are explicit. Cooperative cancellation checks occur between bounded reads; a blocked operating-system read cannot be forcibly interrupted.

Manifest fingerprints detect ordinary file/name/size/time changes; they are not cryptographic authenticity checks. Metadata changes reject stale page reads. Restoring a comic bookmark requires the captured source identity and manifest.

## Evidence and scope

The format tests use original small books with genuine embedded PNG data. They check namespaced FB2, deflated FB2.ZIP, multiple EPUB spine documents, explicit nav/NCX and heading fallback, notes outside the linear spine, and Unicode local filenames. They assert that navigation targets resolve to the intended source blocks, and cover malformed inputs, DRM, traversal, remote image references and resource limits.

MOBI tests cover original MOBI6/PalmDOC/HUFF and KF8 structures, malformed offsets
and dictionary cycles, budget failures, encryption rejection and deterministic
input mutations. Genuine corpus qualification additionally uses:

- [SICP, second edition](https://github.com/twcamper/sicp-kindle/tree/ac3391c200c0796b376c80d97913e1d359a87994): a full combined MOBI6/KF8 file with HUFF/CDIC in both parts.
- [Pro Git](https://github.com/marcelmay/lib-mobi/blob/f561c201d447a3498af60be7f33fd08b7ea3067d/core/src/test/resources/progit-en.984.mobi): a full combined file whose KF8 includes an auxiliary flow beyond the PalmDOC main-text length.
- [The Origin of Species, sixth edition](https://github.com/kroo/mobi-python/blob/e442fe03f2b5de670a37c4ae755df282b980d1ce/test/CharlesDarwin.mobi): standalone MOBI6 with PalmDOC compression and Windows-1252 text.

Checks compare decoded bytes with a pinned independent MIT decoder, resolve
navigation/image references, decode retained images and load the documents through
Reader. An independently produced HUFF/uncompressed pair also has equal normalized
text and image fingerprints. These input books remain private qualification data;
they are not bundled with Reader or copied into committed test fixtures.

Those focused checks do not establish fidelity for every book or terminal. Terminal rendering, focus, interactive scrolling and restoration require their own verification described in the [developer guide](developers.md).


## Standalone Markdown resources

Reader parses blocks and inline spans in process. Event text borrows the decoded
input or temporary storage for one synchronous call. The adapter copies values
into the document and propagates errors immediately. Entity references are
decoded once. A code fence language is authored evidence, not a guessed language.

The local resource context reserves the larger of decoded source bytes and
retained model string bytes before reading images, then adds each distinct encoded
raster and local stylesheet payload. `maxExpandedBytes` is a logical-content cap,
not an RSS cap. Source, block, nesting, paragraph and image limits remain separate.
Canonical resource paths must remain below the source document directory; no
network, scripts, font loading or external viewer is involved. Missing resources
and containment/size failures propagate instead of silently discarding integrity
errors. Encoded resources are owning and raster decoding remains lazy.

## Standalone HTML/XHTML

The file extension selects actual HTML versus XML parsing. HTML bytes are decoded
with the shared strict decoder and optional `--encoding`; meta charset sniffing
is not implemented. XHTML retains its XML encoding rules. The shared semantic
walker borrows its DOM synchronously and returns owning strings/resources.
The new fragment-only navigation option defaults off for existing container
loaders, preserving their cross-member navigation rules.

Local CSS is loaded synchronously during preparation, within both style and
expanded-content caps. Optional unsupported CSS can fall back to semantic markup;
missing/unsafe/oversized referenced files remain errors outside the optional-CSS
catch. Disabling CSS explicitly performs no stylesheet I/O. Raw source and decoded
content reserve the larger content bound; final owning block/link/anchor/contents
strings and generated image identifiers are admitted before any encoded image
read. Distinct CSS and raster payloads add to that bound. This is not a process
memory cap or full XML/HTML/CSS conformance claim. Images remain lazily decoded.

## Compiled HTML Help (.chm) {#compiled-html-help-chm}

Reader accepts ITSF version 2 and 3 files. It reads uncompressed section 0 and lazily obtains the LZX-compressed section 1 as a bounded section cache; the CHM document is then processed eagerly into Reader’s owning text model. The default topic, topics referenced by the authored contents, and remaining HTML topics are visited in that order. An authored `.hhc` supplies hierarchical contents; if unavailable, headings form the fallback. Supported HTML uses the existing local-image, CSS subset and code-presentation pipeline. Internal links use normal document navigation, search, positions and recent-book state.

HTML text decoding accepts UTF-8, UTF-8 BOM, BOM-marked UTF-16, Windows-1251 and Windows-1252. Unsupported declared code pages are rejected instead of guessed. Scripts and ActiveX are not executed; external/remote resources are not fetched, and no converter or Windows Help viewer is invoked. Unsupported binary navigation features are omitted, with readable headings available as fallback. Rendering is reflowed terminal text, not browser or Windows Help layout.

`Limits::maxChmEntries` bounds directory entries (100,000 by default), `Limits::maxChmIndexBytes` bounds directory/index storage (64 MiB), and `Limits::maxChmWorkUnits` separately bounds cumulative archive processing, LZX decoding and book processing (512 MiB units). The first-read compressed-section cache is bounded by the expanded-content limit. Existing 64 MiB input, paragraph and per-instance CSS limits also apply; CSS additionally consumes shared book-work budget. The 128 MiB expanded-content limit applies separately to the archive cache, cumulative decoded book inputs, and cumulative retained document output. The last counter includes text, repeated link/anchor strings, resources, title and authored contents together; these are separate processing phases rather than one total memory cap. These are logical limits, not a total RSS cap.

## Word 97–2003 binary documents (.doc)

The native CFB reader recognizes the compound-file signature before using `.doc` as a fallback hint; a different CFB file is reported as unsupported. It extracts supported Word 97–2003 document streams and rejects encryption/obfuscation and older dialects. Text decoding supports UTF-16 and the exact compressed-Unicode encoding defined by [MS-DOC](https://learn.microsoft.com/en-us/openspecs/office_file_formats/ms-doc/)—it does not guess arbitrary legacy code pages.

Paragraph and character properties, bold/italic/underline, styles and heading contents, alignment, insets and spacing are mapped into Reader’s reflowable text model. Authored monospaced code styles are kept, with the existing code-inference pipeline available for unmarked code. Bookmarks/internal hyperlinks, footnotes/endnotes and return links are retained. Supported inline PNG/JPEG pictures are shown; table text is made readable. Text-box stories are appended in logical order, without preserving their original floating placement. Unsupported vector/TIFF/floating drawings use caption fallback.

This is not exact Word pagination or font layout. Macros, OLE, active fields and external-resource fetching are not run. The parser is native C++ and adds no application dependency. [MS-CFB](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-cfb/) defines the compound-file container.

## DOCX packages

[WordprocessingML structure](https://learn.microsoft.com/en-us/office/open-xml/word/structure-of-a-wordprocessingml-document)
and [style inheritance](https://learn.microsoft.com/en-us/dotnet/api/documentformat.openxml.wordprocessing.basedon)
provide the source mapping. Package relationships select the main part rather than
a hard-coded filename; its declared content type must identify a DOCX document.
Styles, numbering and note parts are bounded and namespace-aware. Style cycles,
missing critical parts/references and root/path errors fail explicitly. Supported
MCE fallbacks are selected once; unrelated foreign markup is not body prose.

Each prepared XML part owns its tree and cached namespace bindings; views never
escape the loader. Raw/decoded XML content is charged once per distinct member.
The opt-in bounded BlockWriter admits paragraph bytes and retained text/link/
anchor/contents metadata before growing. Final model strings and generated image
IDs are admitted before encoded raster reads; image content is decoded lazily by
the existing view. ZIP declared expansion, read CRC, members, nesting, paragraph,
model and raster bounds remain separate logical caps, not a process RSS cap.
Existing two-argument writers retain their prior behavior.

## ODT packages

[OpenDocument 1.3 text schema](https://docs.oasis-open.org/office/OpenDocument/v1.3/os/part3-schema/OpenDocument-v1.3-os-part3-schema.html)
defines the namespace-based content mapping. The mimetype member must identify
application/vnd.oasis.opendocument.text; the package manifest is checked before
body extraction and encrypted members are rejected. content.xml is required;
styles and metadata parts are optional. Namespace aliases are accepted while
foreign lookalikes are ignored. Style inheritance is bounded and cycle-checked.

ODT uses the same owning XML/package admission and deferred raster loading as
DOCX. The adapter preserves readable text structure rather than office page
geometry. Explicit ODF spaces become NBSP in prose and literal spaces in authored
code; zero text:c emits nothing, and an omitted count means one. Embedded
objects, scripts, external images, page furniture and complex drawings do not
execute or become body prose. Unsupported image types retain descriptive text.

Repeated ODT row/cell traversal has independent cumulative visit and byte-work
admission before dispatch/lookup. Per-node costs are cached against stable owning
XML nodes; cached identity uses node equality, not hash values alone. The visit
cap uses maxBlocks and byte-work cap uses maxExpandedBytes. Ignored nodes and
attribute names/values count too, so repetition cannot multiply a large ignored
subtree or string lookup without consuming the work bounds.

## RTF streams

The [Microsoft RTF 1.9.1 specification](https://officeprotocoldoc.z19.web.core.windows.net/files/Archive_References/%5BMSFT-RTF%5D.pdf)
defines group/control syntax, Unicode fallback, fields and picture destinations.
The native reader implements a bounded reading subset; it does not incorporate
the specification's sample implementation. Group state is scoped, numeric
parameters and binary lengths are checked, ignored destinations remain opaque,
and the Unicode alternative of upr/ud is selected once.

Signed Unicode code units are paired before UTF-8 emission. The scoped uc count
skips logical fallback tokens, including hex/control/binary forms; brace
delimiters are handled by the group parser. Font charset affects byte decoding.
Windows-1251/1252 are supported; unsupported active non-ASCII byte code pages
fail instead of guessing. Header metadata, font/style tables and field
instructions are not ordinary body text. Internal HYPERLINK results remain
navigable; external instructions do not execute or fetch resources.

PNG/JPEG picture data is admitted separately from text. Hex/binary payloads are
validated before allocating their owning encoded resources; nested picture
metadata is not payload. Final text/model identifiers are admitted before image
reads/decoding, and pixels stay lazy in the existing ImageStore. Raw input and
retained model content use the larger bound, with encoded raster payloads added
to the expanded-content ledger. These are logical limits, not an RSS cap.
Unsupported vector/DIB pictures retain an alternative, and compatibility picture
pairs do not duplicate a supported primary image. Fixed office pagination, arbitrary
fields, OLE, scripts and external data access are outside this reading subset.

An unsupported legacy font glyph in listtext/pntext is replaced by a generic
bullet after scoped marker capture. Supported ASCII/Unicode markers are retained;
the exception does not enable an unsupported code page for ordinary text.
Hidden/deleted content suppresses nontext picture/note side effects as well as
text; ordinary nested formatting groups can explicitly restore visible text.

RTF group nesting is limited to 64, including the root. The grammar index rejects
deeper input before semantic recursion. This conservative bound is verified on
the ordinary Windows executable stack, including MSVC Debug; supporting arbitrary
depth by increasing the application stack is not part of the contract.

RTF control/group visits across the indexing and semantic passes use their own
Limits::maxRtfWorkEvents budget (default 8,388,608; zero rejects RTF). This is
independent of maxBlocks, which still bounds retained blocks and structural
collections. Large escaped-text or formatting streams need not retain many
blocks. File/expanded bytes, encoded images, paragraph bytes and nesting limits
remain independent; changing the work budget does not relax those guards.

Quoted RTF HYPERLINK arguments recognize escaped quotation marks and escaped
backslashes in the decoded field instruction. Only those field-string escapes
are removed from the local bookmark argument; percent/hash/Unicode identities
remain literal. Tooltip/target switches alone cannot turn an external base into a
local link. Unterminated quoted instructions remain invalid.

Some exported RTF books retain absolute web addresses for notes already present
in the local document, with a compound bookmark argument such as `note#note`.
Reader can recover this specific export pattern without network access. Both
halves must name authored bookmarks at the same local block; an existing literal
compound bookmark prevents reinterpretation. A reciprocal pair between distinct
authored bookmark sections must use the same exact HTTP(S) base before that base
is inferred as local. Only qualifying compound links of that base are restored,
including one-way notes; ordinary external targets, other bases and ambiguous
aliases remain inactive. This is an export-repair heuristic, not a general URL
identity test. Raw bookmark names are not percent-decoded. A hidden field cannot
establish reciprocity, and generated contents anchors are not origin evidence.


RTF paragraph layout retains li/ri block insets and signed fi first-line indents,
including inherited paragraph styles and pard resets. Explicit metric values,
including zero, override style defaults before or after the style reference;
scoped overrides do not leak out of their groups. Paper/section width and
left/right margins provide the source text-box width; horizontal metrics become
fractions of the terminal reading width. This supports an indented front-matter
block without inventing a two-column table. Insets are reduced in a narrow
viewport so at least one wide grapheme still fits whenever the viewport allows it.

The sb/sa spacing is divided by a nominal source line height from fs/sl/slmult,
then rounded to blank terminal rows. Positive absolute line spacing is a minimum;
negative spacing is exact, and multiple spacing scales the nominal font height.
Defaults use 12-point text and the RTF default page box. An invalid page box or
nonpositive font size falls back to those readable metrics. The first visible
text run establishes paragraph geometry; inline font changes do not split a
paragraph. LayoutOptions::maxParagraphSpacingRows caps each spacing request
(default two, zero hides spacing), independently of the total maxRows cap.
These are reflow approximations, not reproduction of physical page typography.
Images, floating objects, tabular page columns and page decorations do not acquire
paragraph insets through this adapter.

## Container detection and RAR comics

RAR4/RAR5 signatures select CBR independently of the filename. ZIP directories
are inspected with bounded metadata: EPUB container/MIME markers, DOCX package
markers or Word main-part MIME type, ODT MIME and FB2 members take precedence
over raster-page members. A ZIP containing supported raster pages otherwise
selects CBZ. Thus RAR renamed to `.cbz`, ZIP renamed to `.cbr`, and a renamed
EPUB/DOCX/ODT still select the corresponding loader. Strong FB2 XML, RTF and
MOBI signatures also override extension hints. TXT/Markdown and markup without
a strong signature keep their existing extension and encoding policies. A
filename cannot enable an unsupported archive codec or bypass validation.

RAR uses native BSD libarchive 3.8.11 without extraction to disk. Indexing owns
only names, sizes and archive descriptors; a page read owns a fresh decoder and
returns only that page's encoded bytes. RAR5 solid archives may require decoding
and discarding predecessors, so late-page/random reads can be slower. RAR4 solid
archives, encrypted headers/pages, split volumes and archive links/redirections
are unsupported and report explicit errors. Self-extracting executables are not
recognized by scanning for embedded signatures. CRC/payload errors may appear
when the corresponding page is read rather than during metadata indexing.

`ComicLimits` bounds entries, index metadata, archive/page size, individual RAR
headers (default 2 MiB), dictionary admission (default 256 MiB) and input plus
decoded/discarded work per operation (default 1 GiB). Compressed RAR4 conservatively
requires the worst-case 256 MiB dictionary admission; RAR5 dictionary fields are
checked against the configured limit and the reader's supported 64 MiB maximum.
These logical/dictionary limits are not a hard process RSS cap. Cancellation is
checked between bounded operations; it cannot interrupt a blocked OS read or an
individual internal decoder block. Ordinary ZIP and folder behavior is retained.

## CB7 / 7z comics

A six-byte 7z signature selects the raster-page source independently of its suffix.
The pinned BSD libarchive 7zip reader uses the pinned 0BSD liblzma decoder, linked
statically. Copy, LZMA and LZMA2 are supported, including solid data and compressed
headers; supported branch/Delta filters are retained. Encryption, split volumes,
self-extracting archives and other codecs (including PPMd, BZip2 and Deflate) are
unsupported. Detection is not a promise that every archive codec is readable.

Only names/sizes are retained during indexing. Encoded metadata can be decoded
then; image members are read only on request. Each read owns a fresh cursor, so
reverse and concurrent requests share no seek position. Reading a late solid page
can repeat predecessor decompression. No archive member is extracted to disk.
Names, duplicate identities, source stamps, encoded-page bounds and present CRCs
(including zero-valued CRC32) are validated. Existing viewport, cache, cancellation
and bookmark behavior applies to CB7 pages.

`ComicLimits::maxSevenZipMemoryBytes` defaults to 256 MiB per synchronous decoder
operation. A generated copy of the pinned 7zip translation unit routes its
allocations and liblzma allocations through a scoped budget. The upstream source
remains unchanged. This is not a total-process RSS cap: common libarchive state,
filename conversion, owning index/output buffers and allocator bookkeeping lie
outside it and retain their separate limits. Unbudgeted codecs are rejected.
`maxSevenZipWorkBytes` defaults to 1 GiB of input, decoded chunks and cursor work,
including encoded headers and solid predecessors. Cancellation is cooperative at
these boundaries; a codec step or blocked OS read is not forcibly interrupted.

On POSIX, archive conversion uses a scoped per-thread `C.UTF-8` locale (or
`C.utf8`). The decoder requires one of these locales to be available, as on the
supported WSL2 Ubuntu environment; absence reports an I/O diagnostic. The
previous thread locale is restored after decoder cleanup, including failure
paths. No Reader operation changes the process-global locale.

## PDF fixed pages

The PDF signature takes precedence over a misleading extension. The default PDF
source retains a file-backed document and owning metadata. The native engine
owns the input bytes. Neither creates temporary page files. Opening synchronously indexes
page count, geometry, title and usable outline destinations. Requested pages are
rasterized by the page worker. PDFium may parse additional source structures while
indexing or rendering; lazy pixels do not imply that all parser work is deferred.

The default `--pdf-engine pdfium` keeps the full fixed-page behavior.
The experimental [C++ engine](../libs/pdf/README.md) accepts classic xref
tables, hybrid references, selected linearized files, revision chains and a
subset of xref and object streams. It paints raw, JPEG, JPEG 2000 and Flate
images, including four-channel JPEG, selected packed samples, predictors,
stencil masks and grayscale soft masks. It decodes common CCITT Fax and
JBIG2 profiles directly. The library guide lists unsupported segment types.
ICCBased images use alternate device colors without profile conversion.
The renderer also supports paths, Form XObjects and text, including
embedded TrueType, Type 1 and CFF outlines. Process colors and blending are approximate.
Standard font shapes are approximate. Text stays part of the fixed page in Reader.
The engine indexes at most 10,000 pages and caps decoded samples and each RGB
raster separately at 64 MiB. Reader's configured limits still apply. Nearest-neighbor
sampling can differ from PDFium at image edges.

- Up to 32 MiB the native renderer prepares all page programs at open.
  Explicit `native` mode allows 262,144 syntax values, 128 MiB of cumulative
  syntax charges and 268,435,456 work units for the complete eager parse.
  It also limits the work of each render independently. The compatibility
  mode retains its smaller eager budget.
- In `native` mode, larger files up to `PdfOptions::maxIndexedBytes` (128 MiB
  by default) use a shared immutable index and per-request compilation.
  A page can fail independently of a successful open. The index and each page
  have separate limits of 262,144 values, 128 MiB of cumulative syntax charges
  and 268,435,456 work units. Codec scratch space and process RSS are separate.
- `prefer-native` requires eager classification. It delegates files above 32 MiB,
  multiple cross-reference sections, annotations, page labels and extended
  image and print profiles to PDFium.
  It never changes engines in response to a rendering error.

See the
[comparison corpus and tolerances](pdf-comparison.md).

The fixed source raster uses `--pdf-dpi N` (36–300, default 144). View fit, zoom
and pan reuse those pixels. Increasing view zoom does not change source DPI.
The existing source-RGB cache, viewport cropping and SIXEL output bounds apply.
`--page-mib` is an encoded comic-image limit, not the size cap for a complete PDF.

| PDF admission | Default |
| --- | ---: |
| Source file length | 512 MiB |
| Indexed pages | 100,000 |
| Owning/temporary metadata charge | 8 MiB |
| Visited outline entries, including invalid targets | 100,000 |
| Source raster resolution | 144 DPI |
| Allowed source resolution | 36–300 DPI |

`PdfOptions` exposes the independent file, page, metadata, outline and DPI bounds
to C++ callers; only DPI is exposed as a dedicated CLI option. These limits are
independent: satisfying the page-count limit does not guarantee that the metadata
or pixel budget is sufficient. Each requested RGB raster also uses
`Limits::maxImagePixels` (16,777,216 by default) and the paged-source RGB reservation
budget (`--cache-mib`, default 128 MiB). Eviction cannot release a reservation while
an external pixel owner still retains the page.

Page results own RGB24 pixels. PDFium renders through a borrowed bitmap view of
that storage, and the native page/bitmap/render session is retired before pixels
are returned. No intermediate PNG/BMP conversion or external process is used.
The source checks ordinary file size/time identity before and after indexing and
rendering; fingerprints detect ordinary changes, not malicious replacement with
matching metadata or cryptographic authenticity.

Native PDFium parser, font and codec scratch allocations are outside the model's
RGB budget and these logical metadata charges; neither is a total RSS cap.
Progressive rendering and file callbacks observe cooperative cancellation. A
native page-parser call, codec step or blocked OS read is not forcibly interrupted.

F4 uses authored outline entries with usable local page destinations, preserving
hierarchy; if there are no usable entries, the reader presents the page list.
The PDF `Title` metadata supplies its display title when available, otherwise the
filename is used. Position and recent-book state follow the paged path.
`--no-images` hides complete PDF pages and retains navigation with a placeholder;
it does not create a text-only PDF representation. F7 shows the raster again.

Encrypted files, even those opened by some readers with an empty password, are
unsupported. The adapter starts no JavaScript, XFA, embedded program, external
link handler, browser or converter. This is fixed-page viewing, without PDF text
search/reflow/selection, code highlighting, interactive forms or active page links.
The selected native build is PDFium chromium/8244 without V8 or XFA. Its exact
runtime archives, hashes and source/license inventory are maintained with the
[dependency notices](../THIRD_PARTY_NOTICES.md).


## Standalone source and large text

Recognized source filenames and suffixes use the same language catalogue as embedded
code highlighting. Source opens literally, retaining blank lines, tabs and language
provenance; an explicit syntax language overrides a filename hint. Strong document
signatures retain priority over misleading source suffixes. The chooser shows all
files, including named files without a suffix such as `Makefile` and `Dockerfile`.

Recognized standalone source files of every size and TXT/text above the default
eager 64 MiB limit use bounded original-byte windows. Their metadata does not contain
a whole-file block list. Reader uses the SDK's shared `ByteDocumentSource`, native document viewer
and literal search, retaining 64-bit original-byte bookmarks in a separate profile.
The shared Portals engine provides local PREVIEW colors immediately and refines
full-source context automatically on a worker. Sealed EXACT artifacts keep styles
and indexes in quota-controlled scratch files with bounded RAM caches. There is
no whole-source text copy or RAM-resident token vector. Navigation does not wait
for full-source qualification or restart that job. Ambiguous source suffixes
retain plain colors until an explicit language is selected.

Bounded decoding supports UTF-8, UTF-16LE/BE, UTF-32LE/BE and Windows-1251/1252.
Other explicit codecs and explicit TXT reflow report unsupported format; increasing
the eager limit or silently substituting another codec is not the fallback. Source
layout remains literal. AUTO/strict AUTO use provisional BOM/UTF-8 projection;
viewing a window or seeking to EOF never establishes complete-file validation.
Malformed text and decoded U+0000 are rejected in the viewed window.

Progress and search use original byte offsets and the known byte extent. No exact
total line count is invented. One/Two pages use the native bounded viewer's columns,
including its narrow-width fallback. This route does not enable streaming EPUB,
Office or other containers and preserves their existing loader/resource limits.

Interactive console listings retain Reader's prompt/output roles and prevent printed
quotes from changing the following command's lexical state. Recognized transcripts
use the existing finite annotation policy on workers (128 KiB per group); oversized
or inconclusive transcripts stay readable with a typed highlighting limitation.
Ordinary source-code groups and standalone source use the scalable shared backend.
