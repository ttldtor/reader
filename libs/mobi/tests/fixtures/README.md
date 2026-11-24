# Original parser fixtures

The format-* MOBI/flat-AZW3 fixtures were generated for Reader and contain original
short markup and a generated 2x2 PNG. They are test data, not copied user books.
The flat version-8 file is a compatibility case, not evidence of structural KF8
reconstruction. A DRM-marked fixture carries an encryption flag and must be rejected.

Additional structural KF8 corpus provenance is recorded separately with its generator.

`format-link-target.mobi` is original markup with a filepos target inside its own hyperlink label. Reader tests verify that both the prefix and suffix remain linked after HTML parsing.

`format-single-block.mobi` has one visible paragraph and several EXTH metadata fields; metadata must not consume Reader logical blocks.
