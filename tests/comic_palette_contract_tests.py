# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Regression tests for palette-independent comic SIXEL checks."""
import unittest
from comic_smoke import first_draw_color


def frame(body):
    return b'\x1bP0;0;0q"1;1;20;20' + body + b'\x1b\\'


class PaletteTests(unittest.TestCase):
    def test_legacy_palette(self):
        self.assertEqual(first_draw_color(frame(b'#28;2;0;100;0#255;2;100;100;100#28!20~')), (0, 100, 0))

    def test_arbitrary_registers_and_background(self):
        self.assertEqual(first_draw_color(frame(b'#7;2;100;0;0#201;2;0;100;0#201???~')), (0, 100, 0))

    def test_color_change_is_detected(self):
        self.assertEqual(first_draw_color(frame(b'#28;2;100;0;0#28~')), (100, 0, 0))

    def test_malformed_or_missing_palette_fails(self):
        for body in (b'#5~', b'#5;2;0;101;0#5~', b'#5;2;0;100;0#5?', b'!0~'):
            with self.subTest(body=body), self.assertRaises(ValueError):
                first_draw_color(frame(body))


if __name__ == '__main__':
    unittest.main()
