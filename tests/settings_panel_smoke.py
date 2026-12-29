# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check the inline Settings panel through owned Windows ConPTY or Linux PTY.

Run: python tests/settings_panel_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR
--profile selects dark32/dark48/light32/light48; default runs all four. Repeat
--case to select structure, navigation, values, resize or resume (restart and
stored values); all is the default. Each run creates an original image-free
Markdown book and isolated state, starts/closes only owned hidden children, and
retains VT, input traces, reconstructed text/colors and JSON observations in a
NEW directory. No builds, user books/state, network, clipboard or installation.
Optional font rows are checked when the executable includes those features and
reported explicitly when absent. --conpty-dll selects an existing Windows runtime.
Captures establish terminal cells/colors, not physical pixels, raster font shape,
accessibility API state, FPS or performance. --self-test checks only deterministic
frame/value/focus parser contracts; it does not qualify a Reader executable.
Exit 0: pass/help; 1: assertion/runtime/I/O failure; 2: invalid arguments.
--help and --self-test require no input paths and create no files or processes.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import sys
import time
import traceback
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True

ESCAPE, UP, DOWN = b'\x1b', b'\x1b[A', b'\x1b[B'
LEFT, RIGHT, HOME, END = b'\x1b[D', b'\x1b[C', b'\x1b[H', b'\x1b[F'
TAB, BACKTAB, ENTER, SOURCE = b'\t', b'\x1b[Z', b'\r', b'\x1b[1;2S'
GROUPS = ('Appearance', 'Controls', 'Reading', 'Book typography', 'Source', 'Document tools')
OPTIONS = ('Theme', 'Formula font', 'Label font', 'Keymap', 'Pages', 'Reading width',
           'Focus marker', 'Alignment', 'Images', 'Book style', 'First indent',
           'Paragraph gap', 'Heading gap', 'Hyphenation', 'New-book align',
           'Source width', 'Line numbers', 'Text encoding', 'Fit page/width', 'Zoom in', 'Zoom out')
CHOICES = {'Theme': ('Auto', 'Light', 'Paper', 'Dark', 'Midnight'),
           'Formula font': ('Serif', 'Sans', 'Mono'), 'Label font': ('Serif', 'Sans', 'Mono'),
           'Keymap': ('Standard', 'Vim', 'Emacs'), 'Pages': ('One', 'Two'),
           'Reading width': ('Column', 'Full'), 'Source width': ('Column', 'Full', 'No wrap'),
           'Focus marker': ('Off', 'On'), 'Line numbers': ('Off', 'On')}
COMMANDS = OPTIONS[-4:]
PALETTES = {'Auto': ('#d8dee9', '#2e3440'), 'Dark': ('#d8dee9', '#2e3440'),
            'Light': ('#4c4f69', '#eff1f5'), 'Paper': ('#48392d', '#faf4e3'),
            'Midnight': ('#dde2e5', '#101319')}
STORE = {'Theme': ('preferences.xml', 'theme', {v: v.lower() for v in CHOICES['Theme']}),
         'Keymap': ('keymap-selection.xml', 'profile', {v: v.lower() for v in CHOICES['Keymap']}),
         'Pages': ('layout-selection.xml', 'mode', {'One': 'one-page', 'Two': 'two-pages'}),
         'Reading width': ('view-options.xml', 'reading-width', {'Column': 'column', 'Full': 'full-width'}),
         'Source width': ('view-options.xml', 'source-width', {'Column': 'column', 'Full': 'full-width', 'No wrap': 'no-wrap'}),
         'Formula font': ('view-options.xml', 'formula-font', {'Serif': 'serif', 'Sans': 'sans', 'Mono': 'mono'}),
         'Label font': ('view-options.xml', 'label-font', {'Serif': 'serif', 'Sans': 'sans', 'Mono': 'mono'})}
CASES = ('structure', 'navigation', 'values', 'resize', 'resume')
MAX_OPTIONS, WAIT_SECONDS = 24, 8


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def canonical(caption):
    return 'Two' if caption == 'Two (1 here)' else caption


@dataclass(frozen=True)
class Option:
    name: str
    value: str
    row: int
    first: int
    last: int
    focused: bool


class SettingsFrame:
    """One accepted immutable observer snapshot; coordinates never survive input."""
    def __init__(self, screen):
        self.screen = screen
        rows = [''.join(row) for row in screen.grid]
        tops = [y for y, row in enumerate(rows) if '╭─[ Settings ]' in row]
        require(len(tops) == 1, 'Expected exactly one native Settings frame')
        self.top = tops[0]
        self.left = rows[self.top].index('╭─[ Settings ]')
        self.right = rows[self.top].find('╮', self.left)
        require(self.right > self.left, 'Settings right frame corner is absent')
        bottoms = [y for y in range(self.top + 1, len(rows))
                   if rows[y][self.left:self.left + 1] == '╰' and rows[y][self.right:self.right + 1] == '╯']
        require(bottoms, 'Settings bottom frame is clipped')
        self.bottom = bottoms[0]
        require(rows[self.top][self.right - 3:self.right] == '[x]', 'Native Close must occupy the final three inner top cells')
        require(not any('╭─[ Appearance ]' in row for row in rows), 'Inline Theme opened an Appearance window')
        self.options, self.groups = {}, {}
        paper = screen.colors[self.top][self.left][1]
        for y in range(self.top + 1, self.bottom):
            inside = rows[y][self.left + 1:self.right]
            require(not re.search(r'\[\s*(?:Apply|Cancel|Close)\s*\]', inside), 'Settings retained obsolete footer controls')
            require(inside.strip() != 'Settings', 'Settings has a duplicate heading row')
            for group in GROUPS:
                x = rows[y].find(group, self.left + 1, self.right)
                if x < 0 or inside[:x - self.left - 1].strip():
                    continue
                if inside[x - self.left - 1 + len(group):].strip(' │┃║░▒▓█▐▌▏▕↑↓▲▼'):
                    continue
                styles = screen.colors[y][x:x + len(group)]
                require(all(bold and fg != bg for fg, bg, bold in styles), 'Section is not readable bold text: ' + group)
                previous = rows[y - 1][self.left + 1:self.right - 1]
                spaced = group == GROUPS[0] or (y > self.top + 1 and not previous.strip())
                self.groups[group] = spaced
            for name in OPTIONS:
                if name in COMMANDS:
                    match = re.match(r'\s*\[\s*(' + re.escape(name) + r')(?:[^\]]*)\]', inside)
                    if not match:
                        continue
                    caption = name
                    x = self.left + 1 + match.start(1)
                    background = paper
                else:
                    match = re.match(r'\s*' + re.escape(name) + r'\s+\[\s*([^\]]*?)\s*\]', inside)
                    if not match:
                        # A visible label is still a failure if focus clipped its value away.
                        if re.match(r'\s*' + re.escape(name) + r'(?:\s|$)', inside):
                            raise AssertionError('Setting value is absent from the label row: ' + name)
                        continue
                    caption = match.group(1).strip()
                    x = self.left + 1 + match.start(1)
                    label_x = rows[y].index(name, self.left + 1, self.right)
                    background = screen.colors[y][label_x][1]
                    require(caption and caption != '>', 'Focused value was replaced by a marker: ' + name)
                    if name in CHOICES:
                        require(canonical(caption) in CHOICES[name], 'Unexpected or clipped current value: ' + name + '=' + caption)
                require(name not in self.options, 'Ambiguous duplicate visible setting: ' + name)
                ink = screen.colors[y][x:x + len(caption)]
                require(ink and all(fg != bg for fg, bg, _ in ink), 'Unreadable setting value: ' + name)
                focused = all(bold and bg != background for _, bg, bold in ink)
                self.options[name] = Option(name, caption, y, x, x + len(caption), focused)
        selected = [option.name for option in self.options.values() if option.focused]
        close_style = screen.colors[self.top][self.right - 2]
        if close_style[2] and close_style[1] != paper:
            selected.append('[x]')
        require(len(selected) == 1, 'Expected one colored focused option or native Close, got ' + repr(selected))
        self.focus = selected[0]


def observe_settings(session, label='settings-observation', *, focused=None, expected=None, previous_focus=None):
    """Wait for a complete fresh frame, then retain that exact coordinate/color snapshot."""
    deadline, failure = time.monotonic() + WAIT_SECONDS, None
    while time.monotonic() < deadline:
        session.child.wait(lambda text: '╭─[ Settings ]' in text, label, timeout=max(.01, deadline - time.monotonic()))
        session.child.settle()
        try:
            frame = SettingsFrame(session.observe())
            require(focused is None or frame.focus == focused, 'Unexpected Settings cursor: ' + frame.focus)
            require(previous_focus is None or frame.focus != previous_focus, 'Settings cursor has not advanced')
            if expected:
                name, wanted = expected
                require(name in frame.options and canonical(frame.options[name].value) == wanted,
                        'Expected ' + name + '=' + wanted)
            session.capture(label, screen=frame.screen)
            return frame
        except AssertionError as error:
            failure = error
            time.sleep(.04)
    raise AssertionError('Unsettled Settings frame: ' + str(failure))


def settings_menu_position(text):
    """Resolve only the menu row, excluding document titles containing Settings."""
    matches = [(match.start(1), y) for y, row in enumerate(text.splitlines())
               if (match := re.match(r'^│\s+(Settings)(?=\s+[█│])', row))]
    require(len(matches) == 1, 'Expected one Settings menu row')
    return matches[0]


def open_settings(session, label='settings-open'):
    """Open the real menu command using its scoped current coordinates."""
    if '╭─[ Settings ]' not in session.text():
        from reader_ui_smoke import waitSettled
        if 'Menu / Tab focus' not in session.text():
            session.send(b'\x1bOQ')
        text = waitSettled(session, lambda text: 'Menu / Tab focus' in text,
                           label + '-menu')
        x, y = settings_menu_position(text)
        x += len('Settings') // 2
        session.send(f'\x1b[<0;{x + 1};{y + 1}M\x1b[<0;{x + 1};{y + 1}m'.encode())
    frame = observe_settings(session, label)
    session.send(HOME)
    session.idle()
    return observe_settings(session, label + '-first', focused='Theme')


def focus_setting(session, name, label='settings-focus'):
    """Use semantic option order and fresh colored rows; headers/disabled rows cannot qualify."""
    require(name in OPTIONS, 'Unknown setting label: ' + name)
    current = observe_settings(session, label + '-before')
    for index in range(MAX_OPTIONS):
        if current.focus == name:
            return current
        key = HOME if current.focus == '[x]' else (UP if OPTIONS.index(current.focus) > OPTIONS.index(name) else DOWN)
        previous = current.focus
        session.send(key)
        session.idle()
        current = observe_settings(session, label + '-' + str(index), previous_focus=previous)
    raise AssertionError('Setting navigation exceeded the finite option count: ' + name)


def value(session, name):
    """Read one same-row value from a fresh native modal snapshot; never a global text match."""
    frame = SettingsFrame(session.observe())
    require(name in frame.options, 'Setting is not visible: ' + name)
    return canonical(frame.options[name].value)


def change_setting(session, name, direction=1, label='settings-change'):
    frame = focus_setting(session, name, label + '-focus')
    before = canonical(frame.options[name].value)
    choices = CHOICES[name]
    wanted = choices[(choices.index(before) + direction) % len(choices)]
    session.send(LEFT if direction < 0 else RIGHT)
    session.idle()
    return observe_settings(session, label, focused=name, expected=(name, wanted))


def select_setting(session, name, wanted, label='settings-select'):
    require(wanted in CHOICES[name], 'Unsupported setting value: ' + wanted)
    frame = focus_setting(session, name, label + '-focus')
    for index in range(len(CHOICES[name])):
        if canonical(frame.options[name].value) == wanted:
            return frame
        frame = change_setting(session, name, 1, label + '-' + str(index))
    raise AssertionError('Finite setting failed to reach ' + wanted)


def close_settings(session, label='settings-closed', *, native_x=False):
    """Dismiss with fresh native Close coordinates or Escape and recover the real book/menu."""
    if native_x:
        frame = SettingsFrame(session.observe())
        x, y = frame.right - 2, frame.top
        session.send(f'\x1b[<0;{x + 1};{y + 1}M\x1b[<0;{x + 1};{y + 1}m'.encode())
    else:
        session.send(ESCAPE)
    from reader_ui_smoke import waitSettled
    waitSettled(session, lambda text: '╭─[ Settings ]' not in text, label)
    if 'Menu / Tab focus' in session.text():
        session.send(b'\x1bOQ')
        session.idle()
    return session.text()


def stored(state, name):
    path, attribute, _ = STORE[name]
    try:
        return ET.parse(state / path).getroot().get(attribute)
    except (FileNotFoundError, ET.ParseError):
        return None


def check_stored(state, name, caption):
    require(stored(state, name) == STORE[name][2][canonical(caption)], 'Current/stored setting differs: ' + name)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def scan(session, label):
    session.send(HOME)
    session.idle()
    frame = observe_settings(session, label + '-home', focused='Theme')
    visited, seen, gaps, rows = [], set(), set(), {}
    for index in range(MAX_OPTIONS):
        visited.append(frame.focus)
        seen.update(frame.groups)
        gaps.update(name for name, spaced in frame.groups.items() if spaced)
        rows.update({name: canonical(option.value) for name, option in frame.options.items()})
        previous = frame.focus
        session.send(DOWN)
        session.idle()
        frame = observe_settings(session, label + '-' + str(index))
        if frame.focus == previous:
            break
    else:
        raise AssertionError('Settings did not reach a finite final enabled option')
    require(visited[-1] == 'Text encoding', 'End navigation did not skip unavailable document tools')
    require('Images' in rows and 'Images' not in visited, 'Image-free fixture did not expose and skip disabled Images')
    require(set(GROUPS) == seen and set(GROUPS) == gaps, 'Six bold, separately spaced Settings groups were not observed')
    require({'Theme', 'Keymap', 'Pages', 'Reading width', 'Source width', 'Line numbers'} <= set(visited),
            'Required Settings options are not keyboard reachable')
    return dict(visited=visited, values=rows, fonts=[name for name in ('Formula font', 'Label font') if name in rows])


def navigation(session):
    session.send(HOME)
    session.idle()
    first = observe_settings(session, 'navigation-home', focused='Theme')
    session.send(DOWN)
    session.idle()
    second = observe_settings(session, 'navigation-down')
    require(second.focus != first.focus and second.focus not in GROUPS, 'Down reached a heading')
    session.send(UP)
    session.idle()
    observe_settings(session, 'navigation-up', focused='Theme')
    session.send(TAB)
    session.idle()
    observe_settings(session, 'navigation-tab', focused=second.focus)
    session.send(BACKTAB)
    session.idle()
    observe_settings(session, 'navigation-backtab', focused='Theme')
    session.send(END)
    session.idle()
    observe_settings(session, 'navigation-end', focused='Text encoding')


def cycle_values(session, state, fonts):
    expected = {}
    for name in ('Theme', 'Keymap', 'Pages', 'Reading width', 'Source width', *fonts):
        choices = CHOICES[name]
        select_setting(session, name, choices[0], 'cycle-' + name)
        frame = change_setting(session, name, -1, 'wrap-left-' + name)
        require(canonical(frame.options[name].value) == choices[-1], 'Left did not wrap: ' + name)
        frame = change_setting(session, name, 1, 'wrap-right-' + name)
        require(canonical(frame.options[name].value) == choices[0], 'Right did not wrap: ' + name)
        for choice in (*choices[1:], choices[0]):
            frame = change_setting(session, name, 1, 'choice-' + name + '-' + choice)
            require(canonical(frame.options[name].value) == choice, 'Choice order changed: ' + name)
            check_stored(state, name, choice)
            if name == 'Theme':
                option = frame.options[name]
                label_x = ''.join(frame.screen.grid[option.row]).index('Theme', frame.left + 1, frame.right)
                require(frame.screen.colors[option.row][label_x][:2] == PALETTES[choice], 'Theme did not apply immediately: ' + choice)
        wanted = {'Theme': 'Midnight', 'Keymap': 'Emacs', 'Pages': 'Two', 'Reading width': 'Full',
                  'Source width': 'No wrap', 'Formula font': 'Mono', 'Label font': 'Sans'}[name]
        select_setting(session, name, wanted, 'retained-' + name)
        check_stored(state, name, wanted)
        expected[name] = wanted
    return expected


def resize_source(session, state, width, height):
    select_setting(session, 'Source width', 'No wrap', 'resize-source-selected')
    for columns, rows in ((32, 24), (48, 24), (32, 12), (48, 24), (width, height)):
        if session.sizes[-1][1:] != (columns, rows):
            session.resize(columns, rows)
        observe_settings(session, f'resize-{columns}x{rows}', focused='Source width', expected=('Source width', 'No wrap'))
    change_setting(session, 'Source width', -1, 'resize-cursor-left')
    require(value(session, 'Source width') == 'Full', 'Resize lost the lower Settings cursor')
    change_setting(session, 'Source width', 1, 'resize-cursor-right')
    check_stored(state, 'Source width', 'No wrap')


def return_to_reading(session, original, label):
    from native_smoke import reading_mark
    from reader_ui_smoke import waitSettled
    if 'Menu / Tab focus' in session.text():
        session.send(b'\x1bOQ')
        session.idle()
    session.send(ESCAPE)
    waitSettled(session, lambda text: reading_mark(text) == original and 'Menu / Tab focus' not in text, label)


def source_width_anchor(session, state, original):
    from reader_ui_smoke import waitSettled
    session.send(SOURCE)

    def source_byte(text):
        match = re.search(r'(?:Markdown|Source)\s*\|\s*byte\s+(\d+)\s*/', text)
        return int(match[1]) if match else None

    text = waitSettled(session, lambda text: '[Source]' in text and source_byte(text) is not None, 'source-before-settings')
    anchor = source_byte(text)
    open_settings(session, 'source-width-settings')
    select_setting(session, 'Source width', 'Column', 'source-column-active')
    select_setting(session, 'Source width', 'No wrap', 'source-nowrap-active')
    check_stored(state, 'Source width', 'No wrap')
    close_settings(session, 'source-width-dismissed')
    waitSettled(session, lambda text: '[Source]' in text and source_byte(text) == anchor, 'source-byte-unchanged')
    session.send(SOURCE)
    return_to_reading(session, original, 'source-reading-anchor-unchanged')


def encoding_command(session, original):
    from reader_ui_smoke import waitSettled
    open_settings(session, 'encoding-settings')
    focus_setting(session, 'Text encoding', 'encoding-focus')
    session.send(ENTER)
    waitSettled(session, lambda text: '╭─[ Text encoding ]' in text and '╭─[ Settings ]' not in text, 'encoding-native-command')
    session.send(ESCAPE)
    waitSettled(session, lambda text: '╭─[ Text encoding ]' not in text, 'encoding-cancelled')
    return_to_reading(session, original, 'encoding-anchor-unchanged')


def original_book(evidence):
    path = evidence / 'settings-panel-source.md'
    data = '# Original Settings fixture\n\nSETTINGS_START original image-free paragraph.\n\n'
    data += '```cpp\nreturn 42; // SETTINGS_SOURCE\n```\n\n'
    data += ''.join(f'ORIGINAL_{index:03d} reading paragraph with unchanged source bytes.\n\n' for index in range(90))
    with path.open('x', encoding='utf-8', newline='\n') as stream:
        stream.write(data)
    return path


def run_profile(args, evidence, theme, width, *, book=None, height=24, cases=CASES):
    from native_smoke import reading_mark
    from reader_ui_smoke import Session, waitSettled
    name = f'settings-panel-{theme}{width}'
    state = evidence / (name + '-state')
    state.mkdir()
    book = original_book(evidence) if book is None else book
    before, checks, expected = digest(book), [], {}
    with Session(args, evidence, name, book, columns=width, rows=height, theme=theme, state=state,
                 default_colors={}, extra_args=['--text-mode', 'reflow']) as session:
        initial = waitSettled(session, lambda text: '[Reading]' in text and reading_mark(text) is not None, 'reading-ready')
        original = reading_mark(initial)
        open_settings(session)
        inventory = scan(session, 'structure')
        if 'navigation' in cases:
            navigation(session)
        if 'values' in cases or 'resume' in cases:
            expected = cycle_values(session, state, inventory['fonts'])
        if 'resize' in cases:
            resize_source(session, state, width, height)
            if expected:
                expected['Source width'] = 'No wrap'
        close_settings(session, 'native-x-dismissed', native_x=True)
        return_to_reading(session, original, 'native-x-anchor-unchanged')
        open_settings(session, 'escape-settings')
        close_settings(session, 'escape-dismissed')
        return_to_reading(session, original, 'escape-anchor-unchanged')
        if 'resize' in cases:
            source_width_anchor(session, state, original)
        if 'navigation' in cases:
            encoding_command(session, original)
        checks.extend(session.checks)
    if 'resume' in cases:
        with Session(args, evidence, name + '-restart', book, columns=width, rows=height, state=state,
                     default_colors={}, extra_args=['--text-mode', 'reflow']) as session:
            waitSettled(session, lambda text: reading_mark(text) == original and '[Reading]' in text, 'restart-anchor')
            open_settings(session, 'restart-settings')
            for option, wanted in expected.items():
                focus_setting(session, option, 'restart-' + option)
                require(value(session, option) == wanted, 'Restart lost current value: ' + option)
                check_stored(state, option, wanted)
            close_settings(session, 'restart-dismissed')
            return_to_reading(session, original, 'restart-reading-anchor')
            checks.extend(session.checks)
    require(digest(book) == before, 'Settings modified the original source book')
    result = dict(name=name, checks=checks, source_sha256=before, reading_anchor=original,
                  font_rows=inventory['fonts'], omitted_optional_fonts=[name for name in ('Formula font', 'Label font') if name not in inventory['fonts']],
                  expected_stored=expected, cases=list(cases), physical_pixels_verified=False)
    (evidence / (name + '-result.json')).write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    return result


def run_profiles(args, evidence, profiles=('dark32', 'dark48', 'light32', 'light48'), *, results=None, cases=CASES):
    book, checks = original_book(evidence), []
    for profile in profiles:
        match = re.fullmatch(r'(dark|light)(32|48|144)', profile)
        require(match is not None, 'Unsupported Settings profile: ' + profile)
        row = run_profile(args, evidence, match[1], int(match[2]), book=book, height=32 if match[2] == '144' else 24, cases=cases)
        if results is not None:
            results.append(row)
        checks.extend(row['checks'])
    return checks


def self_test():
    """Exercise only the new modal-scoped same-row parser and focused-value negatives."""
    from types import SimpleNamespace
    normal, selected = ('#d8dee9', '#2e3440', False), ('#2e3440', '#88c0d0', True)
    def screen(caption='Dark', outside=True, focus=True, formula_focus=False):
        rows = [' ' * 48 for _ in range(12)]
        rows[0] = ('Theme [ WRONG ]' if outside else '').ljust(48)
        rows[2] = '  ╭─[ Settings ]' + '─' * 23 + '[x]╮' + ' ' * 5
        right = rows[2].index('╮')
        for y in range(3, 10):
            rows[y] = ('  │' + ' ' * (right - 3) + '│').ljust(48)
        rows[10] = ('  ╰' + '─' * (right - 3) + '╯').ljust(48)
        rows[4] = ('  │ Theme        [ ' + caption + ' ]').ljust(right) + '│' + ' ' * (47 - right)
        rows[5] = ('  │ Formula font [ Serif ]').ljust(right) + '│' + ' ' * (47 - right)
        colors = [[normal for _ in range(48)] for _ in range(12)]
        formula_x = rows[5].index('Serif')
        if formula_focus:
            colors[5][formula_x:formula_x + 5] = [selected] * 5
        x = rows[4].index(caption, rows[4].index('['))
        colors[4][x:x + len(caption)] = [selected if focus and not formula_focus else normal] * len(caption)
        return SimpleNamespace(grid=[list(row[:48]) for row in rows], colors=colors)
    frame = SettingsFrame(screen())
    require(frame.focus == 'Theme' and frame.options['Theme'].value == 'Dark', 'Parser escaped modal bounds')
    for sample in (screen('>'), screen(''), screen(focus=False)):
        try:
            SettingsFrame(sample)
        except AssertionError:
            pass
        else:
            raise AssertionError('Parser accepted a missing/hidden/unfocused current value')
    collision = '│    Read book       ││ Original Settings fixture │\n│    Settings        ││ book body                │'
    require(settings_menu_position(collision) == (5, 1), 'Menu resolver selected document text')
    try:
        settings_menu_position('Original Settings fixture')
    except AssertionError:
        pass
    else:
        raise AssertionError('Menu resolver accepted document text without a command')
    from unittest.mock import patch

    class FakeSession:
        def __init__(self, advances):
            self.child = self
            self.advances = advances
            self.sent = []
            self.observations = 0
        def wait(self, predicate, label, timeout):
            require(predicate('╭─[ Settings ]'), 'Missing fake Settings')
        def settle(self):
            pass
        def observe(self):
            self.observations += 1
            return screen(formula_focus=self.advances and self.observations >= 3)
        def capture(self, label, screen):
            pass
        def send(self, key):
            self.sent.append(key)
        def idle(self):
            pass

    now = [0.0]
    def sleep(seconds):
        now[0] += seconds
    with patch.object(time, 'monotonic', side_effect=lambda: now[0]), patch.object(time, 'sleep', side_effect=sleep):
        delayed = FakeSession(True)
        require(focus_setting(delayed, 'Formula font').focus == 'Formula font', 'Delayed focus was missed')
        require(delayed.sent == [DOWN], 'Delayed focus resent a key')
        now[0] = 0.0
        stalled = FakeSession(False)
        try:
            focus_setting(stalled, 'Formula font')
        except AssertionError as error:
            require('Settings cursor has not advanced' in str(error), 'Wrong stalled focus failure')
            require(WAIT_SECONDS <= now[0] < WAIT_SECONDS + .04 + 1e-9, 'Changed focus deadline')
            require(stalled.sent == [DOWN], 'Stalled focus resent a key')
        else:
            raise AssertionError('Unchanged focus was accepted')
    return 8


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, help='Existing native Reader; required except --help/--self-test')
    parser.add_argument('--evidence-dir', type=Path, help='NEW output directory; required for live checks')
    parser.add_argument('--conpty-dll', type=Path, help='Optional installed Windows ConPTY runtime')
    parser.add_argument('--profile', choices=('dark32', 'dark48', 'light32', 'light48'), help='One profile; default all four')
    parser.add_argument('--case', action='append', choices=('all', *CASES), help='Repeat to select groups; resume checks a fresh process with this run\'s isolated saved state')
    parser.add_argument('--self-test', action='store_true', help='Run eight deterministic parser/menu/focus checks without input paths/processes/files')
    args = parser.parse_args(argv)
    if args.self_test:
        if any((args.exe, args.evidence_dir, args.profile, args.case, args.conpty_dll)):
            parser.error('--self-test must be used alone')
        print(f'Passed {self_test()} Settings parser contracts; no live Reader checks.')
        return 0
    if not args.exe or not args.evidence_dir:
        parser.error('--exe and --evidence-dir are required for live checks')
    if not args.exe.is_file():
        parser.error('--exe must name an existing executable')
    cases = CASES if not args.case or 'all' in args.case else tuple(dict.fromkeys(args.case))
    evidence = args.evidence_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=False)
    report = dict(passed=False, executable_sha256=digest(args.exe), profiles=[],
                  physical_pixels_verified=False, performance_measured=False)
    try:
        run_profiles(args, evidence, (args.profile,) if args.profile else ('dark32', 'dark48', 'light32', 'light48'), results=report['profiles'], cases=cases)
        report['passed'] = True
    except Exception:
        report['error'] = traceback.format_exc()
        raise
    finally:
        (evidence / 'summary.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print('Inline Settings terminal checks passed.')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
