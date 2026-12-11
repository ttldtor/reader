# Reader text annotation contract

**Contract version 1.** The shared-result Reader adapter is described under
[Implemented adapter](#implemented-adapter); the ownership and presentation
requirements below remain applicable.

Portals owns the common contract in `docs/text-annotations.md` and its Russian
counterpart `docs/ru/text-annotations.md`. This document specifies Reader's
consumer and adapter obligations. Portals supplies the common snapshot, result,
bounded scanner and publication APIs. Reader retains its existing Lexilla engine
and authored-book policy.

## Source coordinates and qualification

Reader annotations address an immutable owning UTF-8 snapshot of logical code
text after format decoding. They do not address raw EPUB ZIP, HTML/XML markup or
terminal cells. A source adapter identifies the book's logical resource, compatible
lineage, exact content revision, region identity and coordinate representation.
A physical filename alone does not establish a version.

A book can contain several language profiles. A region can be processed with its
own profile and options; the adapter retains a checked map back to paragraph and
span byte boundaries. Concatenated paragraphs, canonical separators, transcript
masks and the lexer-private EOF newline do not become unqualified offsets into
another representation. Published intervals exclude the private EOF suffix.
The original text, block/anchor identities, hyperlinks and authored formatting
remain unchanged.

Reusable semantic results are keyed by this snapshot identity, content revision,
representation, profile/options revision and backend identity. Completion admission
also checks the consuming view's lifetime and request generation. These two keys
are separate: one result can serve compatible views without making one view's
cancellation invalidate another view's owned result. Undo that restores identical
bytes still has a new content revision; old results cannot be applied by equality
of lengths, filenames or visible text alone.

Reader's mixed-document presentation revision may change with a theme or search
selection. It is not automatically a content revision for lexical caching.

## Roles without loss

The common boundary carries a namespaced semantic key and a direct, known fallback
role. It does not replace Reader's richer vocabulary with the current Portals
`SemanticRole` enumeration. Unknown keys remain in the owned result; unsupported
styling uses the declared fallback. Fallback does not recursively follow another
unknown key. Key storage is either owned directly or pinned through an immutable
interning owner retained by the result; bare deferred views into provider storage
are invalid.

The following table covers every current Reader role. Key spellings illustrate
the reserved `syntax.*` and `reader.*` namespaces; a future provider version owns
its concrete vocabulary. This does not freeze a complete cross-provider catalogue
or public enum. Distinct Reader role identities must survive adaptation even when
several keys have the same fallback. `NORMAL` means ordinary body presentation;
it does not erase structural or authored formatting.

| Reader `CodeToken` | Semantic key | Existing Portals fallback |
| --- | --- | --- |
| `NONE` | No annotation | No override |
| `TEXT` | `syntax.normal` | `NORMAL` |
| `KEYWORD` | `syntax.keyword` | `KEYWORD` |
| `TYPE` | `syntax.type` | `IDENTIFIER` |
| `FUNCTION` | `syntax.function` | `IDENTIFIER` |
| `VARIABLE` | `syntax.variable` | `IDENTIFIER` |
| `STRING` | `syntax.string` | `STRING` |
| `NUMBER` | `syntax.number` | `NUMBER` |
| `COMMENT` | `syntax.comment` | `COMMENT` |
| `OPERATOR` | syntax.operator | `OPERATOR` |
| `PUNCTUATION` | `syntax.punctuation` | `OPERATOR` |
| `PREPROCESSOR` | `syntax.preprocessor` | `MARKUP` |
| `TAG` | `syntax.tag` | `MARKUP` |
| `ATTRIBUTE` | `syntax.attribute` | `IDENTIFIER` |
| `PROMPT` | `reader.prompt` | `NORMAL` |
| `OUTPUT` | `reader.output` | `NORMAL` |
| `ERROR` | `reader.error` | `NORMAL` |
| `DIFF_ADDED` | `reader.diff-added` | `NORMAL` |
| `DIFF_REMOVED` | `reader.diff-removed` | `NORMAL` |
| `DIFF_HEADER` | `reader.diff-header` | `MARKUP` |

Common `syntax.identifier`, `syntax.heading` and `syntax.markup` keys may be
produced by the existing Portals scanner adapter even though Reader does not have
a one-to-one enum for them. The mapping above is a design obligation for a future
adapter, not an assertion that the current APIs already expose namespaced keys.

Reader resolves `authoredToken` versus inferred `token` before publishing a
single syntax layer. It retains the original author data. Book-title language
hints, publisher code regions, prompts and transcript-output policies remain
Reader concerns; editing source does not automatically acquire those policies.

## Geometry and composition

Ranges are sorted, nonoverlapping half-open intervals in snapshot UTF-8 bytes,
with positive checked length and valid scalar boundaries. Gaps mean no syntax
override. Layout retains ownership of grapheme boundaries, CRLF and other line
separators, tab expansion, wrapping and clipping.

Reader's baseline projection is `CLUSTER_FIRST`: the resolved annotation at a
grapheme's first scalar supplies its syntax presentation. A range boundary inside
a combining or ZWJ cluster never splits its glyph or cell geometry. A scalar-only
annotation boundary does not authorize an editing boundary. Other projection
policies require an explicit consumer contract, not an accidental clipping result.

Reader composes structural/body and authored attributes, resolved syntax,
hyperlink presentation, then search-match presentation. Search wins foreground,
background and emphasis where it applies. Reader does not currently have an editor
caret or text-selection compositor. TextArea's selection and caret obligations
belong to its own consumer contract. Semantic styling changes only the attributes
it declares; a fallback does not reset unrelated authored bold/italic/underline,
links or the structural code-row background.

A theme change reprojects semantic roles onto the new palette and invalidates
presentation as needed. It does not rerun lexing or mutate source/history. There
is one text layout and one existing paint path. No token widgets, competing
terminal-output owner or independent raster layer are introduced.

## Work, lifetime and failure

A worker owns or pins its immutable input and result storage. It does not retain
Reader paragraph views, a live editor `GraphemeText`, UI references or callback
local storage. Publication validates qualification, coverage, interval bounds and
budgets before replacing the applicable immutable annotation result.

Final validation and commit are serialized with source edits, intent changes and
view retirement on the consumer's mutation owner/executor, or by a proven
equivalent atomic transaction. A valid lifetime/publication guard covers that
whole boundary; UI state is not borrowed before the guard is established. No
user callback, suspension or unsynchronized mutation can occur between the live
qualification check and commit. Notifications follow accepted state. This does
not make `FiniteTextDocument` thread-safe or introduce a new scheduler.

Bounds distinguish admitted/pinned input, copied text, role-key bytes, run count,
retained result bytes, working/staging storage, checkpoints and work per turn.
Shared ownership and temporary overlap between old/new results must be accounted
for by the owning service. Logical annotation accounting is not process RSS or a
guaranteed SourceBudget consumer admission. Source cancellation does not release
memory that an executing engine or retained frame still owns.

Checkpoint support is optional. Every checkpoint is qualified by the caller;
its lexer state includes delayed prefixes and output. A scalar admission frontier
is not an emitted-token frontier. `NEED_INPUT`, `WORK_LIMIT`, `OUTPUT_FULL`, EOF
finalization and EOF output drain remain distinct. Exact coverage is claimed only
for a completed, context-proven interval. Preview coverage is explicit and cannot
be passed off as exact.
Exactness is relative to the selected lexical profile. It does not prove program
semantics, complete language grammar or the accuracy of automatic language choice.

Edits invalidate all context-dependent suffix annotations. Plain current text
remains readable while new annotations are pending or unavailable; old-revision
colors never attach to new text. A first resident editor may cold-relex in bounded
turns. Any later suffix reuse must prove unchanged source suffix, compatible
options/representation and equivalent full lexical state. Matching one token,
line or visible color is insufficient.

Cooperative providers check cancellation between bounded calls. A whole-region
Lexilla invocation is not a preemptible quantum: an adapter must declare its
bounded region/containment strategy and check cancellation before and after the
call. Neither paint nor an unbounded editor-input callback runs the lexer. A stale,
cancelled, malformed, unsupported or resource-limited result leaves usable current
plain text and cannot roll back an accepted edit, selection history or Undo.

## Implemented adapter

`include/reader/syntax_annotations.hpp` exposes `annotateCodeRegion` for one
explicitly selected language and `codeAnnotationRole`/`codeAnnotationToken` for
the lossless role mapping above. The caller supplies a book resource, session,
content revision, region identity and shared `SourceBudget`. The adapter derives
the logical representation, canonical language, options and pinned Lexilla
version; it does not accept a guessed backend label as evidence of exactness.

The returned `TextAnnotations` owns the original logical UTF-8 snapshot and a
validated semantic result. Its finite coverage excludes Lexilla's private EOF
suffix. Byte-preserving NBSP/narrow-NBSP normalization and transcript masks affect
only the private lexer copy. Cancellation is checked before and after the
nonpreemptible region call and while constructing output. This does not preempt
Lexilla or add persistent incremental checkpoints.

`CodeAnnotationOptions` separates source bytes, retained runs, result capacity
and admitted bridge storage. The bridge envelope covers known adapter buffers;
it is not a hard quota on every upstream Lexilla allocation or process RSS.
Upstream allocation failures return a typed failure. Callers must retain the
work owner until a nonpreemptible call actually ends. The common bounded scanner
has a different implementation and its own per-turn work limits.

The synchronous `highlightCode` pass uses these results, checks the region map,
resolves authored roles first and stages paragraph spans before replacement.
Author spans may be byte fragments of one scalar: the checked map preserves those
bytes and attributes, while common annotation intervals remain scalar-aligned.
The final layout retains CLUSTER_FIRST. Synthetic region separators never become
book span ranges. Region failure leaves the existing authored presentation.
The published-span/run and annotation-byte limits remain separate from
`SyntaxOptions::maxSharedBytes`, which bounds shared admission capacity.

## Synchronous book loading and editable integration

The Reader API (`include/reader/syntax.hpp`) remains a synchronous book pass.
It can replace span storage, invalidate borrowed references and leave earlier
regions annotated if a later region fails. The current Lexilla bridge
(`src/syntax/lexer_document.hpp`)
keeps line state only for that pass and has no persistent incremental checkpoint
or preemption API. The region adapter adds cooperative cancellation points around
that call; it does not turn book loading into a background editor service.

Reader's presentation adapter (`src/render/portals_document.cpp`) already maps
roles through `ThemePalette` (`include/reader/theme.hpp`), separately from lexical
classification. Its current mixed-document API is a local consumer integration;
this document does not require TextArea to depend on that pending API. Lexilla,
its keyword registry and book heuristics remain optional adapters with their
existing [license notices](../THIRD_PARTY_NOTICES.md).

Before a migration claims compatibility, verify text/anchor preservation, every
role above, unknown-key retention/fallback, Unicode/CRLF and region maps, authored
style precedence, theme changes without lexical work, deferred ownership, strict
resource limits, delayed EOF output, cancelled/stale completion and independent
views. An incremental provider additionally compares edited results against a
fresh exact pass. Common tests do not establish another consumer's physical pixels
or frame rate.
