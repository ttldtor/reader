# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""VT observer regressions. Run: python -m unittest discover -s tests -p test_native_screen.py.
Uses only synthetic VT bytes, creates no files and starts no child processes.
"""
import sys
import unittest
sys.dont_write_bytecode = True
from native_smoke import Screen
from reader_ui_smoke import ColorScreen


class WideCellTests(unittest.TestCase):
    def test_wide_glyph_replaces_previous_narrow_cell(self):
        for screen in (Screen(12, 2), ColorScreen.make(12, 2)):
            with self.subTest(screen=type(screen).__name__):
                screen.feed(b'old-filename\r' + '長い物語'.encode('utf-8') + b'.fb2')
                self.assertEqual(''.join(screen.grid[0]), '長 い 物 語 .fb2')
                self.assertEqual(screen.x, 11)

    def test_wide_continuation_uses_current_colors(self):
        screen = Screen(8, 2)
        screen.feed(b'abcdefgh\r\x1b[38;2;1;2;3m\x1b[48;2;4;5;6m' + '月'.encode('utf-8'))
        self.assertEqual(screen.grid[0][:3], ['月', ' ', 'c'])
        self.assertEqual(screen.styles[0][0], screen.styles[0][1])
        self.assertEqual(screen.styles[0][0], ((1, 2, 3), (4, 5, 6)))


if __name__ == '__main__':
    unittest.main()
