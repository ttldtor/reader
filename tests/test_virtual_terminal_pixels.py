# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
import importlib.util
import unittest
import tempfile
import json
import hashlib
import subprocess
import sys
from pathlib import Path

spec = importlib.util.spec_from_file_location('virtual_terminal_pixels', Path(__file__).with_name('virtual_terminal_pixels.py'))
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

class PngValidation(unittest.TestCase):
    def test_invalid_signature_is_rejected(self):
        with self.assertRaises(ValueError):
            module.png(b'not a png')

    def test_truncated_chunk_is_rejected(self):
        with self.assertRaises(ValueError):
            module.png(b'\x89PNG\r\n\x1a\n' + b'\x00\x00\x00\xffIHDR')

class TraceValidation(unittest.TestCase):
    def valid_trace(self):
        actions = [('resize', None), ('send', '1b5b42'), ('send', '1b5b42'),
                   ('send', '1b5b42'), ('send', '1b5b48'), ('resize', None),
                   ('send', '1b5b32317e')]
        events = [{'kind': kind, 'raw_offset': index + 1, **({'hex': key} if key else {})}
                  for index, (kind, key) in enumerate(actions)]
        for index, event in enumerate(events):
            event.update(columns=112 if index in (0, 6) else 32,
                         rows=40 if index in (0, 6) else 24)
        events[0].update(next_columns=32, next_rows=24)
        events[5].update(next_columns=112, next_rows=40)
        return events

    def test_rejects_inconsistent_recorded_geometry(self):
        for index in (0, 3, 6):
            events = self.valid_trace()
            events[index]['columns'] = 80
            with self.assertRaisesRegex(ValueError, 'geometry'):
                module.validate_events(events, 7)

    def test_rejects_bad_offset(self):
        events = self.valid_trace()
        events[2]['raw_offset'] = events[1]['raw_offset']
        with self.assertRaisesRegex(ValueError, 'offset'):
            module.validate_events(events, 7)

    def test_rejects_missing_action_and_narrow_resize(self):
        events = self.valid_trace()
        with self.assertRaisesRegex(ValueError, 'sequence'):
            module.validate_events(events[:-1], 7)
        events[0]['next_columns'] = 80
        with self.assertRaisesRegex(ValueError, 'resize'):
            module.validate_events(events, 7)

    def test_rejects_missing_or_mismatched_pixels(self):
        for probes, mismatches, painted, matches, contrast in [(0, 0, 1, 1, 1), (5, 1, 1, 1, 1), (5, 0, 5, 0, 0), (5, 0, 5, 1, 1)]:
            with self.assertRaisesRegex(ValueError, 'pixel'):
                module.check_probes(probes, mismatches, painted, matches, contrast)
        module.check_probes(5, 0, 5, 5, 5)


class CaptureValidation(unittest.TestCase):
    def test_changed_stream_fails_before_starting_terminal(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / 'source'
            source.mkdir()
            (source / 'session.vt').write_bytes(b'changed')
            (source / 'input-trace.jsonl').write_bytes(b'{}')
            (source / 'capture-identity.json').write_text(json.dumps({
                'schema_version': 1, 'executable_sha256': 'a' * 64,
                'source_commit': 'b' * 40, 'session_sha256': 'c' * 64,
                'input_trace_sha256': hashlib.sha256(b'{}').hexdigest()}))
            result = subprocess.run([sys.executable, str(Path(module.__file__)),
                '--source', str(source), '--out', str(root / 'out'), '--theme', 'dark',
                '--expected-exe-sha256', 'a' * 64, '--expected-source-commit', 'b' * 40],
                capture_output=True, text=True, timeout=10)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Capture hash mismatch', result.stderr)


class HelpContract(unittest.TestCase):
    def test_help_needs_no_display_and_writes_nothing(self):
        import os
        with tempfile.TemporaryDirectory() as directory:
            environment = dict(os.environ)
            environment.pop('DISPLAY', None)
            result = subprocess.run([sys.executable, str(Path(module.__file__)), '--help'],
                                    cwd=directory, env=environment, capture_output=True,
                                    text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('--expected-source-commit', result.stdout)
            self.assertEqual(list(Path(directory).iterdir()), [])

if __name__ == '__main__':
    unittest.main()
