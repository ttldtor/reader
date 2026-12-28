# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Offline contracts for UI color/geometry observations.
Run python tests/ui_observer_contract_tests.py; --help uses unittest help without
sessions, executable, network or persistent files. Exit0 pass/help,1 failure.
Only isolated temporary evidence is written; no product processes are started.
"""
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import reader_ui_smoke as subject


def appearance(palette='dark'):
    fg,bg=((216,222,233),(46,52,64)) if palette=='dark' else ((76,79,105),(239,241,245))
    output=b'\x1b[?2026h\x1b[2J'+f'\x1b[38;2;{fg[0]};{fg[1]};{fg[2]}m\x1b[48;2;{bg[0]};{bg[1]};{bg[2]}m'.encode()
    for y,text in enumerate(('Appearance','[ Dark ]','Preview dialog colors.','[ Apply ]','[ Cancel ]'),2):
        output+=f'\x1b[{y+1};11H'.encode()+('│'+text.ljust(58)+'│').encode()
    return output+b'\x1b[?2026l'


class ObserverContracts(unittest.TestCase):
    def setUp(self):
        self.temporary=tempfile.TemporaryDirectory(prefix='reader-ui-observer-')
        self.addCleanup(self.temporary.cleanup)
        self.prefix=b'\x1b[2J\x1b[1;1HOLD'
        self.events=[]
        self.session=subject.Session.__new__(subject.Session)
        self.session.folder=Path(self.temporary.name)
        self.session.child=SimpleNamespace(raw=bytearray(self.prefix+appearance()),send=self.events.append)
        self.session.sizes=[(0,32,10),(len(self.prefix),80,12)]
        self.session.checks=[]
        self.session.text=lambda:'unrelated live observation'
        self.session.idle=lambda:None

    def test_observation_replays_resize_history(self):
        screen=self.session.observe()
        self.assertEqual((screen.columns,screen.rows),(80,12))
        self.assertEqual(subject.appearanceBounds([''.join(r) for r in screen.grid]),(2,6,11,69))

    def test_native_frame_uses_inner_corners_on_shared_outer_border_row(self):
        rows = ['╭' + '╭─[ Appearance ]'.ljust(29, '─') + '╮╮']
        rows += ['││' + text.ljust(28) + '││' for text in
                 ('[ Dark ]', 'Preview dialog colors.', '[ Apply ]', '[ Cancel ]')]
        rows += ['│╰' + '─'*28 + '╯│']
        self.assertEqual(subject.appearanceBounds(rows), (0, 4, 2, 30))

    def test_choice_uses_current_geometry_and_one_click(self):
        subject.clickAppearanceChoice(self.session,'Dark','dark')
        self.assertEqual(self.events,[b'\x1b[<0;16;4M\x1b[<0;16;4m'])
        trace=json.loads((self.session.folder/'input-trace.jsonl').read_text())
        self.assertEqual((trace['columns'],trace['rows']),(80,12))
        self.assertEqual(trace['hex'],self.events[0].hex())

    def test_matching_palette_uses_resized_observation(self):
        subject.waitPreviewPalette(self.session,'dark','matched')
        snapshot=json.loads((self.session.folder/'matched.json').read_text())
        self.assertEqual((snapshot['columns'],snapshot['rows']),(80,12))
        self.assertIn('Preview dialog colors.',(self.session.folder/'matched.txt').read_text())
        self.assertNotIn('unrelated live observation',(self.session.folder/'matched.txt').read_text())

    def test_wrong_palette_remains_failure(self):
        with patch.object(subject.time,'monotonic',side_effect=[0,0,9]),patch.object(subject.time,'sleep'):
            with self.assertRaisesRegex(AssertionError,'Timed out waiting for preview palette light'):
                subject.waitPreviewPalette(self.session,'light','wrong')
        self.assertFalse((self.session.folder/'wrong.json').exists())

    def test_incomplete_frame_does_not_publish_new_palette(self):
        self.session.child.raw=bytearray(self.prefix+appearance('light')+appearance('dark')[:-8])
        screen=self.session.observe()
        self.assertEqual(screen.colors[4][11][:2],('#4c4f69','#eff1f5'))
        self.session.child.raw.extend(b'\x1b[?2026l')
        screen=self.session.observe()
        self.assertEqual(screen.colors[4][11][:2],('#d8dee9','#2e3440'))

    def test_closed_modal_remains_failure_despite_earlier_matching_frame(self):
        self.session.child.raw.extend(b'\x1b[?2026h\x1b[2J\x1b[1;1HSettings\x1b[?2026l')
        with patch.object(subject.time,'monotonic',side_effect=[0,0,9]),patch.object(subject.time,'sleep'):
            with self.assertRaisesRegex(AssertionError,'Timed out waiting for preview palette dark'):
                subject.waitPreviewPalette(self.session,'dark','closed')
        self.assertFalse((self.session.folder/'closed.json').exists())

    def test_capture_retains_one_immutable_observation(self):
        screen=self.session.observe()
        self.session.child.raw.extend(b'\x1b[2J')
        self.session.capture('retained',screen=screen)
        self.assertIn('Appearance',(self.session.folder/'retained.txt').read_text())

    def test_resize_is_traced_before_forwarding(self):
        self.session.child.resize=lambda x,y:self.events.append((x,y))
        self.session.resize(48,20)
        trace=json.loads((self.session.folder/'input-trace.jsonl').read_text())
        self.assertEqual(trace['kind'],'resize')
        self.assertEqual((trace['next_columns'],trace['next_rows']),(48,20))
        self.assertEqual(self.events,[(48,20)])


if __name__=='__main__':
    unittest.main()
