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
