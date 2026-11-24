# Formats and limits

Reader opens local books by supported extension. It performs no network fetches, archive extraction to disk or external ebook conversion. Container success does not imply browser-level rendering fidelity.

## Support matrix

| Container | Text and pictures | Contents and internal links | Boundaries |
| --- | --- | --- | --- |
| `.fb2` | Namespace-aware XML; paragraphs, titles, emphasis, alignment attributes and base64 embedded images. | Section/title hierarchy; `id` anchors and internal `a` links. The first unnamed or `main` body precedes named `notes` bodies. | Missing embedded images fail with a descriptive error. Other named bodies are not treated as the main reading stream. |
| `.fb2.zip` / `.zip` | One FB2 member, read in memory through bundled miniz. | Same document semantics as FB2. | Exactly one `.fb2` member is required. Encrypted archives, unsafe/ambiguous member names and failed CRC checks are rejected. |
| `.epub` | Package/container metadata and linear spine order; HTML parsed with Lexbor; referenced local encoded images. | EPUB nav document, otherwise NCX, otherwise headings. Canonical member-path/fragment anchors; local HTML note documents can be loaded after the main spine. | General CSS, scripts, remote resources and encrypted resources are unsupported. Encryption metadata also causes obfuscated resources to be rejected conservatively. |
| `.mobi`, `.azw`, `.azw3` | libmobi reconstructs unencrypted MOBI6 and KF8 HTML/resources and converts CP1252 text. Lexbor handles reconstructed HTML/entities. | Reconstructed internal href/filepos targets; NCX/guide data when supplied by libmobi, otherwise headings. | DRM is reported as unsupported. This is not a claim to support every dictionary, multimedia or vendor-specific MOBI variant. |

The layout is monospaced rather than fixed-page. Font files, arbitrary CSS, floating illustrations, scripted content and publisher typography are not reproduced. Semantic bold/italic and supported paragraph alignment survive extraction. A real hyperlink (`a` with `href`) remains underlined; an anchor with only `id`, or an empty `href`, does not gain underline. Authored underline is preserved. Document alignment attributes override the reader's default where available.

HTML `pre` content preserves line feeds, blank lines, indentation and tabs; tabs advance to four-column logical stops. Wrapping follows grapheme boundaries. Code blocks receive a background; inline `code` and legacy `tt` text use the same Nord foreground/background contrast. `tt` retains ordinary whitespace rules unless it is inside `pre`; it does not identify a preformatted code block. This preserves an authored monospace distinction in a terminal where all prose is already monospaced. The [HTML rendering rules](https://html.spec.whatwg.org/multipage/rendering.html#phrasing-content-3) group `code` and `tt` under the same monospace font. Reader does not implement full syntax-highlighting CSS.

## Images

The document retains owning encoded image bytes and media types. The renderer uses `stb_image` for raster decoding; PNG, JPEG, GIF and BMP are the common intended inputs. Animation, SVG/vector rendering, audio and video are not implemented. An unsupported or corrupt referenced image can produce an image error when its dimensions or pixels are requested; retaining a resource does not prove it can be decoded.

SIXEL output requires a terminal that implements the protocol and suitable pixel cell geometry. `--no-images` enables text-only reading. A resource URI is resolved within its book: percent escapes are decoded, relative paths are normalized, and attempts to leave the archive or fetch an external image are rejected.

## Contents and notes

An explicit EPUB nav/NCX caption is preserved rather than replaced with the visible chapter heading. Nested entries retain depth. When no usable explicit navigation exists, extracted headings provide fallback entries. FB2 sections supply their title hierarchy; MOBI uses reconstructed NCX/guide data when available. A book without either navigation or headings is allowed to have no contents entries.

Internal links refer to canonical keys in `Document::anchors`, whose values identify source blocks. FB2 uses fragment keys such as `#note-one`; EPUB uses keys such as `OPS/notes.xhtml#note-one`; MOBI uses reconstructed part keys such as `part00000.html#note-one`. External hyperlinks do not launch another application.

Named FB2 note bodies are appended after the entire main body. EPUB can append locally linked HTML note documents outside the linear spine. This makes notes reachable without placing them before the main text. A target inside a paragraph jumps to that source block; Reader does not promise character-exact scrolling within a block. Invalid contents targets are omitted from the navigation list.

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

ZIP directory sizes are checked before member decompression. Image dimensions are checked before full raster decoding. MOBI text and font expansion declarations are checked before reconstruction. FB2 decoded resources and repeated EPUB content visits consume the expanded-content budget. Anchor and contents counts are also bounded. Deep XML/HTML/navigation traversal is limited to 256 levels.

These limits do not cap total process memory: parser structures, decoded pixels, image caches, layout rows and terminal output coexist. The image cache and terminal transaction also have their own bounds. A limit violation reports `LIMIT_EXCEEDED`; no partial `Document` is returned.

## Evidence and scope

The format tests use original small books with genuine embedded PNG data. They check namespaced FB2, deflated FB2.ZIP, multiple EPUB spine documents, explicit nav/NCX and heading fallback, notes outside the linear spine, standalone MOBI/KF8, CP1252, PalmDOC compression, filepos links and Unicode local filenames. They assert that navigation targets resolve to the intended source blocks, and cover malformed inputs, DRM, traversal, remote image references and resource limits.

Those focused checks do not establish fidelity for every book or terminal. Terminal rendering, focus, interactive scrolling and restoration require their own verification described in the [developer guide](developers.md).

