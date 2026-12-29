# Settings

The form uses six groups: Appearance, Controls, Reading, Book typography,
Source and Document tools. Each preference keeps its label and current value
on one row. Group headings do not participate in keyboard focus.

Up/Down selects an available parameter; Home/End reaches the first/last available
control. Tab/Shift+Tab also works. Left/Right changes a value in either direction;
Enter, Space or a click advances it. The current value is explicit even when the
control is not focused. Resizing keeps the active option visible.

Theme is an inline choice: Auto, Light, Paper, Dark or Midnight. It updates the
Reader and saves immediately, matching other preferences. It does not open a
second preview window. F12 remains the ordinary theme shortcut. With --no-state,
choices affect only the current session.

Escape and the native close control in the top frame dismiss Settings without
rolling back already saved choices. A separate footer Close is unnecessary.
This does not remove Open/Cancel or Save/Cancel from dialogs with a result.
Document tools may leave Settings to perform their existing operation.

The Reading and Source widths remain independent; one/two-page reading is a
separate option. Typography changes preserve the canonical reading anchor.
Formula and graphical-label faces are independent bundled fonts; they do not
change the terminal's text font. See [graphic fonts](graphic-fonts.md) and
[book typography](book-typography.md).

![Grouped settings in light and dark themes](images/settings-panel-themes.png)

[Keyboard, scrolling, resize and dismissal](images/settings-panel-navigation.gif).
These replay captured terminal cells with an approximate font and illustrative
timing; they are not physical framebuffer or performance measurements.

The examples were captured from a Windows x64 Release build using the published
Portals 0.16.0 SDK. The focused Settings smoke checks light/dark layouts at 32
and 48 columns, keyboard selection, saved values after restart, and resizing to
12 rows. A 144-column case also checks that document text cannot be mistaken for
the Settings menu command. The source document remains unchanged throughout.
