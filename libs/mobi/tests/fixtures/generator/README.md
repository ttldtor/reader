# Structural KF8 fixture provenance

`main.go` contains original test text and generated image pixels. It was run with
the MIT writer github.com/leotaku/mobi at the revision in provenance.json. No Go
code is linked into the parser or Reader; the C++ build/tests use the resulting
committed binary fixtures and need no Go toolchain or network access.

The upstream writer's SKEL control counts did not match its emitted values.
`writer-skel-repair.patch` records the exact correction used on a private source
copy. Regeneration uses a temporary Go module with that pinned writer, applies
the patch to a separate writable checkout, then uses `go mod edit -replace` to
point at it and runs `go run . OUTPUT.azw3` with this source. The original unpatched
output is retained as `malformed-writer-skel.azw3` and must be rejected.

`independent-kf8.azw3` has four reconstructed sections, two authored chapters,
a JPEG generated from original pixels, and a cross-section note link after
multibyte UTF-8 text. This producer creates one fragment per skeleton; the separate
original C++ fixtures cover multiple fragments, nesting and malformed structures.
