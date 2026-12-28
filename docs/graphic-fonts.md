# Fonts for graphics

In **Menu → Settings → Appearance**, choose **Formula font** and **Label font** independently. The compact values **Serif**, **Sans** and **Mono** represent Noto Serif, Noto Sans and Noto Sans Mono. Left/Right moves backward/forward; Enter or a click cycles forward. Reader remembers both choices across sessions; existing settings retain Serif for both. These values stay on the same row as their labels.

The formula choice applies to math blocks and mathematical plot titles. The label choice applies to diagram text, plot axes, ticks and ordinary captions. These bundled faces are rendered into SIXEL graphics; they do not change the terminal text font. Reader does not automatically detect the font chosen in the terminal, so choose the closest available face yourself. Availability of individual mathematical glyphs depends on the selected face.

## Focused UI check

Run `python tests/graphic_fonts_smoke.py --help` for arguments, outputs and exit codes.
With `--exe` and a new `--evidence-dir`, the check uses owned hidden terminals and
retains VT/SIXEL evidence; it does not access user reading state or change terminal fonts.
