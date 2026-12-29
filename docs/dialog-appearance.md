# Dialog appearance

Reader selects one native dialog appearance policy through the scene's
`ControlContext`, for `Dialog`: a rounded frame, a bracketed
caption in its top edge, and an overlay shadow. The separate heading row is
omitted. Open book, document information, Settings and other modals share this
policy; no application-specific replacement dialog is involved. Document info
keeps filename/path fields together and groups its actions on one row.

The native frame title uses readable bold text; bracket ends use the theme accent.
The shadow tints existing cells black at 35% opacity, displaced two columns right
and one row down. It preserves text and does not change hit testing.

![Shared dialog title and shadow in both themes](images/dialog-chrome-themes.png)

![Resize, dismissal and different native dialogs](images/dialog-chrome-navigation.gif)

The images replay actual Windows ConPTY terminal cells, with an approximate font
and illustrative animation timing. Checked at 32/48 columns in dark/light themes:
rounded frame caption and absence of duplicate heading, shadow outside the opaque panel, name draft after
resize, clean repaint after dismissal, Settings, document information and the file
chooser. Styling does not change modal input confinement or shadow hit testing;
the caption is painted by the native frame without adding a heading control.

This requires native frame-heading support in Portals; the previous heading-row
presentation remains the SDK default for existing applications.

Settings now uses inline grouped preferences rather than a nested Appearance
window. The frame gallery above predates that content change; see the current
[Settings captures](settings-panel.md).

## Useful dialog widths

Data dialogs request available width from the managed content column instead of
shrinking to their action labels. Bookmarks is capped at 98 columns; document
information, link addresses and renaming at 82. The native viewport margin still
bounds the panel in small terminals. Settings keeps its two-column preference
layout; the file/directory browser retains its existing adaptive sizing.

| Terminal width | Bookmarks | Document information |
| --- | --- | --- |
| 32 columns | 30 columns | 30 columns |
| 80 columns, 25 rows | 78 columns | 78 columns |
| 160 columns | 98 columns | 82 columns |

Both themes were checked with three distinct named bookmarks, keyboard selection,
name drafts across resize, complete ordinary filenames at 80 columns and readonly
path scrolling. All eight modal kinds were exercised: Bookmarks, Document info,
Open book, Select directory, Settings, Text encoding, Link addresses and Rename
book. These are Windows x64 Release checks against Portals 0.16.0, using isolated
original fixtures and saved terminal output.

![Bookmarks at 80 by 25 in both themes](images/dialog-sizing-themes.png)

The document-information capture is cropped to the title and filename; the
read-only path remains available in the full dialog.

![Document information title and filename at 80 by 25 in both themes](images/dialog-info-sizing-themes.png)

![Bookmark width before and after at the same terminal size](images/dialog-sizing-before-after.png)

![Bookmark width, selection and name draft through resize](images/dialog-sizing-navigation.gif)

The comparisons and animation replay actual captured terminal cells and colors;
the font is approximate and animation timing is illustrative. They do not measure
physical terminal pixels or responsiveness.
