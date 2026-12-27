# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check native graphics sample navigation observations without terminals or binaries.
Run: python tests/native_graphics_contract_tests.py. Uses only offline text fixtures.
Exit 0: pass/help; 1: failure. unittest --help runs no tests or file writes.
"""
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from native_graphics_smoke import at_sample_boundary, decode, matrix_cases, matrix_case_ids, centered_boxes, prose_marker, capture_graphics


class ProseMarkerTests(unittest.TestCase):
    def test_justified_fraction_marker_keeps_original_offset(self):
        # This row is the fraction-narrow-ready text observed in qualification.
        line = '│   Fractions  can  also  occur│'
        match = prose_marker(line, 'Fractions can also')
        self.assertIsNotNone(match)
        self.assertEqual(match.start(), line.index('Fractions'))
        self.assertEqual(match.group(), 'Fractions  can  also')
        self.assertIsNotNone(prose_marker('│Each\tcorner has a label│', 'Each corner'))

    def test_missing_reordered_partial_and_cross_row_phrases_are_rejected(self):
        for text in ('Fractions also can', 'Fractions can', 'NotFractions can also',
                     'Fractions can alsoish', 'Fractions can │ also', 'Fractions\ncan also'):
            with self.subTest(text=text):
                self.assertIsNone(prose_marker(text, 'Fractions can also'))
        self.assertIsNone(prose_marker('visible text', ''))

    def test_punctuation_and_source_bytes_are_not_normalized(self):
        self.assertIsNotNone(prose_marker('│layout.│', 'layout.'))
        self.assertIsNone(prose_marker('layoutX', 'layout.'))
        self.assertIsNone(prose_marker(r'\unknown {x}', r'\unknown{x}'))


class GraphicBackgroundObservationTests(unittest.TestCase):
    def session(self, folder, line, raw=True):
        screen = SimpleNamespace(columns=32, rows=3, grid=[list(line)],
                                 colors=[[('#ffffff', '#000000', False) for _ in line]])
        screen.colors[0][line.index('The') if 'The' in line else 0] = ('#ffffff', '#112233', False)
        definitions = ''.join(f'#{index};2;100;100;100' for index in range(256)).encode('ascii')
        payload = b'"1;1;3;2' + definitions + b'#0B?B'
        return SimpleNamespace(folder=Path(folder), capture=lambda label: screen,
                               child=SimpleNamespace(raw=b'\x1bPq' + payload + b'\x1b\\' if raw else b''))

    def test_justified_marker_observes_the_original_colored_cell(self):
        with TemporaryDirectory() as folder:
            session = self.session(folder, '│    The   first  step toward│')
            captures = capture_graphics(session, 'justified', 'The first step', minimum=1)
            self.assertEqual(len(captures), 1)
            self.assertEqual(captures[0]['cell_background_rgb'], [17, 34, 51])
            self.assertGreater(captures[0]['transparent_pixels_inside_content'], 0)

    def test_partial_marker_and_missing_sixel_are_rejected(self):
        with TemporaryDirectory() as folder:
            with self.assertRaisesRegex(AssertionError, 'No normal-text background observation'):
                capture_graphics(self.session(folder, '│The first stepish│'), 'partial', 'The first step', minimum=1)
            with self.assertRaisesRegex(AssertionError, 'complete SIXEL'):
                capture_graphics(self.session(folder, '│The first step│', raw=False), 'empty', 'The first step', minimum=1)


class MatrixParsingTests(unittest.TestCase):
    def test_lf_and_crlf_cases_and_ids(self):
        text = 'CASE MATH-01\n\n~~~math\nx^2\n~~~\n\nCASE SOURCE-02\n\n~~~plot\ny=unknown(x)\n~~~\n'
        expected = [('MATH-01', 'math', 'x^2'), ('SOURCE-02', 'plot', 'y=unknown(x)')]
        for sample in (text, text.replace('\n', '\r\n')):
            self.assertEqual(matrix_cases(sample), expected)
            self.assertEqual(matrix_case_ids(sample), {'MATH-01', 'SOURCE-02'})

    def test_duplicate_missing_fence_and_wrong_language_rejected(self):
        for text in ('CASE MATH-01\n~~~math\nx\n~~~\nCASE MATH-01\n~~~math\ny\n~~~\n',
                     'CASE MATH-01\n~~~math\nx\n', 'CASE MATH-01\n~~~plot\nx\n~~~\n'):
            with self.assertRaises(AssertionError):
                matrix_cases(text)


class SampleBoundaryTests(unittest.TestCase):
    def test_justified_prose_retains_the_navigation_marker(self):
        text = '[Reading]\n│   The  first   step toward the integral │\n│block 1/10 | byte 0 | justify│'
        self.assertTrue(at_sample_boundary(text, ('The first step',), end=False))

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


class ComplexityCorpusTests(unittest.TestCase):
    def test_annotations_accept_lf_and_crlf_identically(self):
        source = 'CASE MATH-01\n\nCASE DIAGRAM-02\nCASE PLOT-03\n'
        expected = {'MATH-01', 'DIAGRAM-02', 'PLOT-03'}
        self.assertEqual(matrix_case_ids(source), expected)
        self.assertEqual(matrix_case_ids(source.replace('\n', '\r\n')), expected)

    def test_annotations_require_complete_standalone_identifiers(self):
        self.assertFalse(matrix_case_ids('NOT CASE MATH-01\nCASE MATH-\nCASE MATH-01 trailing\n'))


class CenteredDiagramTests(unittest.TestCase):
    def image(self, vertical, skew=False):
        width, height = 180, 180
        rgba = bytearray(width * height * 4)
        def point(x, y):
            rgba[(y * width + x) * 4 + 3] = 255
        boxes = [(10, 10, 59, 49), (65, 10, 114, 49), (120, 10, 169, 49)]
        if vertical:
            boxes = [(50, 10, 129, 49), (50, 65, 129, 104), (50, 120, 129, 159)]
        for left, top, right, bottom in boxes:
            for x in range(left, right + 1):
                point(x, top); point(x, bottom)
            for y in range(top, bottom + 1):
                point(left, y); point(right, y)
            cx, cy = (left + right) // 2, (top + bottom) // 2
            if skew:
                cx -= 12
            for y in range(cy - 3, cy + 4):
                for x in range(cx - 3, cx + 4):
                    point(x, y)
        return width, height, rgba

    def test_horizontal_and_vertical_centered(self):
        for vertical in (False, True):
            self.assertEqual(len(centered_boxes(*self.image(vertical))), 3)

    def test_rejects_left_biased_labels(self):
        for vertical in (False, True):
            with self.assertRaises(AssertionError):
                centered_boxes(*self.image(vertical, skew=True))


if __name__ == '__main__':
    unittest.main()
