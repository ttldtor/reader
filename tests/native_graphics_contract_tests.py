# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check native graphics sample navigation observations without terminals or binaries.
Run: python tests/native_graphics_contract_tests.py. Uses only offline text fixtures.
Exit 0: pass/help; 1: failure. unittest --help runs no tests or file writes.
"""
import unittest
from native_graphics_smoke import at_sample_boundary, decode


class SampleBoundaryTests(unittest.TestCase):
    def test_end_rejects_old_start_even_when_footer_is_visible(self):
        text = '[Reading] The first step Both themes layout. block 1/10 | byte 0 | left'
        self.assertFalse(at_sample_boundary(text, ('Both', 'layout.'), end=True))

    def test_end_requires_last_canonical_block_and_tokens(self):
        self.assertTrue(at_sample_boundary('[Reading] Both layout. block 10/10 | byte 0 | left', ('Both', 'layout.'), end=True))
        self.assertFalse(at_sample_boundary('[Reading] Both layout. block 9/10 | byte 0 | left', ('Both', 'layout.'), end=True))
        self.assertFalse(at_sample_boundary('[Reading] block 10/10 | byte 0 | left', ('Both', 'layout.'), end=True))

    def test_home_rejects_late_or_nonzero_position(self):
        for mark in ('block 10/10 | byte 0', 'block 1/10 | byte 7', 'block 1/10 | image 25%'):
            self.assertFalse(at_sample_boundary('[Reading] The first step ' + mark, ('The first step',), end=False))
        self.assertTrue(at_sample_boundary('[Reading] The first step block 1/10 | byte 0', ('The first step',), end=False))

    def test_loading_source_and_missing_metadata_are_rejected(self):
        for text in ('[Source] Both layout. block 10/10 | byte 0', '[Reading] Loading Both layout. block 10/10 | byte 0', '[Reading] Both layout.'):
            self.assertFalse(at_sample_boundary(text, ('Both', 'layout.'), end=True))


class TransparentRasterTests(unittest.TestCase):
    def test_decoder_retains_a_hole_inside_the_content_bounds(self):
        # Two rows over three columns, with only the four corner pixels painted.
        decoded = decode(b'"1;1;3;2#0;2;100;100;100#0B?B')
        self.assertEqual(decoded[4], [0, 0, 3, 2])
        self.assertEqual(decoded[6], 2)

    def test_opaque_rectangle_has_no_page_background_pixels(self):
        decoded = decode(b'"1;1;3;2#0;2;100;100;100#0!3B')
        self.assertEqual(decoded[6], 0)


if __name__ == '__main__':
    unittest.main()
