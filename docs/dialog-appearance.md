# Dialog appearance

Reader styles the native Portals `dialog-title` and `dialog-panel` classes once in
its shared theme. Bookmarks, Settings, document information, encoding selectors
and file/directory choosers inherit the same policy: a bold full-width title band
and an overlay shadow displaced two columns right and one row down. The title
uses the palette's readable foreground/selection pair; the shadow tints existing
terminal cells black at 35% opacity while retaining their text.

![Shared dialog title and shadow in both themes](images/dialog-chrome-themes.png)

![Resize, dismissal and different native dialogs](images/dialog-chrome-navigation.gif)

The images replay actual Windows ConPTY terminal cells, with an approximate font
and illustrative animation timing. Checked at 32/48 columns in dark/light themes:
full title-row background, shadow outside the opaque panel, name draft after
resize, clean repaint after dismissal, Settings, document information and the file
chooser. Styling does not change modal input confinement or shadow hit testing;
title flex fills the existing panel width without adding another control.

This uses the existing Portals 0.15.0 SDK; no new renderer or SDK API is required.
