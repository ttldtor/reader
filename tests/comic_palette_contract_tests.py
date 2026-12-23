# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Regression tests for palette-independent comic SIXEL checks."""
import unittest
import tempfile
from pathlib import Path
from comic_smoke import painted_colors, green_bottom_ready, wait_green_bottom, red_top_ready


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

    def test_transition_waits_for_green_and_requires_fresh_completed_page(self):
        red = frame(b'#3;2;100;0;0#3~')
        green = frame(b'#2;2;0;100;0#2~')
        self.assertFalse(green_bottom_ready('page 2/3', [red], 0, 'page 2/3'))
        self.assertTrue(green_bottom_ready('page 2/3', [red, green], 0, 'page 2/3'))
        self.assertFalse(green_bottom_ready('page 2/3 Loading', [green], 0, 'page 2/3'))
        self.assertFalse(green_bottom_ready('page 2/3', [green], 1, 'page 2/3'))
        self.assertFalse(green_bottom_ready('page 2/3', [red, red], 0, 'page 2/3'))
        self.assertTrue(green_bottom_ready('page 1/3', [green], 0, 'page 1/3'))
        self.assertFalse(green_bottom_ready('page 2/3', [green], 0, 'page 1/3'))

    def test_red_top_requires_fresh_complete_fit_and_no_green(self):
        red = frame(b'#3;2;100;0;0#3~')
        both = frame(b'#2;2;0;100;0#3;2;100;0;0#2~$#3~')
        ready = 'page 1/3 | fit-width 100%'
        self.assertTrue(red_top_ready(ready, [red], 0, 'page 1/3'))
        self.assertFalse(red_top_ready(ready, [both], 0, 'page 1/3'))
        self.assertFalse(red_top_ready(ready + ' Loading', [red], 0, 'page 1/3'))
        self.assertFalse(red_top_ready(ready, [red], 1, 'page 1/3'))
        self.assertFalse(red_top_ready('page 1/3', [red], 0, 'page 1/3'))

    def test_timeout_retains_transport_and_last_frame(self):
        red = frame(b'#3;2;100;0;0#3~')
        class Fake:
            def __init__(self):
                self.session = self
                self.raw = bytearray(red)
            def wait(self, predicate, description):
                self.assertion = predicate('page 2/3')
                raise TimeoutError(description)
        fake = Fake()
        # Session.raw is callable, whereas the transport's raw field is bytes.
        class Wrapper:
            session = fake
            def wait(self, predicate, description): return fake.wait(predicate, description)
            def raw(self): return bytes(fake.raw)
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaises(TimeoutError):
                wait_green_bottom(Wrapper(), 0, Path(directory), 'timeout', 'permanent red', 'page 2/3')
            self.assertFalse(fake.assertion)
            self.assertEqual((Path(directory) / 'timeout.vt').read_bytes(), red)
            self.assertEqual((Path(directory) / 'timeout.sixel').read_bytes(), red)

    def test_malformed_or_missing_palette_fails(self):
        for body in (b'#5~', b'#5;2;0;101;0#5~', b'#5;2;0;100;0#5?', b'!0~'):
            with self.subTest(body=body), self.assertRaises(ValueError):
                painted_colors(frame(body))


if __name__ == '__main__':
    unittest.main()
