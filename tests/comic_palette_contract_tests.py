# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Regression tests for palette-independent comic SIXEL checks."""
import unittest
from comic_smoke import painted_colors


def frame(body):
    return b'\x1bP0;0;0q"1;1;20;20' + body + b'\x1b\\'


class PaletteTests(unittest.TestCase):
    def test_legacy_palette(self):
        self.assertEqual(painted_colors(frame(b'#28;2;0;100;0#255;2;100;100;100#28!20~')), {(0, 100, 0)})

    def test_arbitrary_registers_and_background(self):
        self.assertEqual(painted_colors(frame(b'#7;2;100;0;0#201;2;0;100;0#201???~')), {(0, 100, 0)})

    def test_color_change_is_detected(self):
        self.assertEqual(painted_colors(frame(b'#28;2;100;0;0#28~')), {(100, 0, 0)})

    def test_background_first_and_green_then_red(self):
        background_green = frame(b'#1;2;10;10;10#2;2;0;100;0#3;2;100;0;0#1~$#2~')
        colors = painted_colors(background_green)
        self.assertIn((0, 100, 0), colors)
        self.assertNotIn((100, 0, 0), colors)
        both = painted_colors(frame(b'#2;2;0;100;0#3;2;100;0;0#2~$#3~'))
        self.assertEqual(both, {(0, 100, 0), (100, 0, 0)})
        self.assertFalse((0, 100, 0) in both and (100, 0, 0) not in both)

    def test_malformed_or_missing_palette_fails(self):
        for body in (b'#5~', b'#5;2;0;101;0#5~', b'#5;2;0;100;0#5?', b'!0~'):
            with self.subTest(body=body), self.assertRaises(ValueError):
                painted_colors(frame(body))


if __name__ == '__main__':
    unittest.main()
