# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Deterministic settings-smoke contract checks; run: python tests/settings_smoke_contract_tests.py."""
import unittest
from unittest.mock import patch
import reader_ui_smoke as ui

DARK = b'\x1b[38;2;216;222;233;48;2;46;52;64m'
LIGHT = b'\x1b[38;2;76;79;105;48;2;239;241;245m'

def frame(color, choice='[ Light ]', native=False):
    rows = ('Appearance', 'Preview dialog colors.', choice, '[ Apply ]', '[ Cancel ]')
    lines = ['Light  │' + row.ljust(25) + '│  Light' for row in rows]
    if native:
        lines[0] = 'Light  ╭─[ Appearance ]'.ljust(33, '─') + '╮  Light'
    return color + '\r\n'.join(lines).encode('utf-8')

class FakeChild:
    def __init__(self, raw=b''):
        self.raw = raw
        self.current = ''
        self.waits = 0
    def wait(self, predicate, label, timeout=8):
        self.waits += 1
        self.current = 'Appearance [ Apply ] [ Cancel ]'
        assert predicate(self.current)
    def settle(self):
        if self.waits == 1:
            self.current = 'Settings'

class FakeSession:
    def __init__(self, raw=b''):
        self.child = FakeChild(raw)
        self.sizes = [(0, 48, 20)]
        self.sent = []
        self.captures = []
        self.observations = []
    def text(self):
        return self.child.current
    def idle(self):
        pass
    def send(self, value):
        self.sent.append(value)
    def observe(self):
        return ui.Session.observe(self)
    def capture(self, label, *, screen=None):
        self.captures.append(label)
        self.observations.append(screen)

class SettingsSmokeContractTests(unittest.TestCase):
    def test_wait_rechecks_after_settle(self):
        s = FakeSession()
        predicate = lambda text: '[ Apply ]' in text and '[ Cancel ]' in text
        self.assertTrue(predicate(ui.waitSettled(s, predicate, 'appearance')))
        self.assertEqual(s.child.waits, 2)

    def test_click_scoped_to_modal_and_rejects_ambiguous_or_wrong_initial_palette(self):
        s = FakeSession(frame(DARK))
        ui.clickAppearanceChoice(s, 'Light', 'dark')
        self.assertEqual(s.sent, [b'\x1b[<0;13;3M\x1b[<0;13;3m'])
        s = FakeSession(frame(DARK, '[ Other ]'))
        with self.assertRaises(AssertionError):
            ui.clickAppearanceChoice(s, 'Light', 'dark')
        self.assertEqual(s.sent, [])
        s = FakeSession(frame(DARK, '[ Light ] [ Light ]'))
        with self.assertRaises(AssertionError):
            ui.clickAppearanceChoice(s, 'Light', 'dark')
        self.assertEqual(s.sent, [])
        s = FakeSession(frame(LIGHT))
        with self.assertRaises(AssertionError):
            ui.clickAppearanceChoice(s, 'Light', 'dark')
        self.assertEqual(s.sent, [])

    def test_native_frame_keeps_choice_and_palette_checks_scoped(self):
        session = FakeSession(frame(DARK, native=True))
        ui.clickAppearanceChoice(session, 'Light', 'dark')
        self.assertEqual(session.sent, [b'\x1b[<0;13;3M\x1b[<0;13;3m'])
        for color, choice in ((DARK, '[ Other ]'), (DARK, '[ Light ] [ Light ]'), (LIGHT, '[ Light ]')):
            with self.subTest(color=color, choice=choice):
                session = FakeSession(frame(color, choice, native=True))
                with self.assertRaises(AssertionError):
                    ui.clickAppearanceChoice(session, 'Light', 'dark')
                self.assertEqual(session.sent, [])

    def test_preview_pumps_posix_output_before_reading_palette(self):
        s = FakeSession(frame(DARK))
        def pump(timeout):
            self.assertEqual(timeout, 0)
            s.child.raw = frame(LIGHT)
        s.child.pump = pump
        ui.waitPreviewPalette(s, 'light', 'preview')
        self.assertEqual(s.captures, ['preview'])
        self.assertIsNotNone(s.observations[0])

    def test_preview_requires_selected_palette(self):
        s = FakeSession(frame(LIGHT))
        ui.waitPreviewPalette(s, 'light', 'preview')
        self.assertEqual(s.captures, ['preview'])
        self.assertIsNotNone(s.observations[0])
        s = FakeSession(frame(DARK))
        with patch.object(ui.time, 'monotonic', side_effect=[0, 0, 9]), patch.object(ui.time, 'sleep'):
            with self.assertRaises(AssertionError):
                ui.waitPreviewPalette(s, 'light', 'preview')
        self.assertEqual(s.captures, [])

class SessionLivenessContracts(unittest.TestCase):
    def test_windows_observes_the_owned_console_child(self):
        from types import SimpleNamespace
        session = object.__new__(ui.Session)
        for live in (True, False):
            session.child = SimpleNamespace(alive=lambda: live)
            with patch.object(ui.os, 'name', 'nt'):
                self.assertEqual(session.alive(), live)

    def test_posix_observes_the_owned_pty_process(self):
        from types import SimpleNamespace
        session = object.__new__(ui.Session)
        for status in (None, 0, 1):
            session.child = SimpleNamespace(process=SimpleNamespace(poll=lambda: status))
            with patch.object(ui.os, 'name', 'posix'):
                self.assertEqual(session.alive(), status is None)


if __name__ == '__main__':
    unittest.main()
