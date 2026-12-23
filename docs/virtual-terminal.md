# Virtual terminal pixel check

Replay retained Reader VT through xterm on an isolated Xvfb display. The capture must contain `capture-identity.json` with schema version 1, source commit, executable SHA-256 and SHA-256 of both `session.vt` and `input-trace.jsonl`. The expected values must be supplied independently.

```sh
xvfb-run -a -s '-screen 0 1280x960x24 -nolisten tcp' python3 tests/virtual_terminal_pixels.py --source CAPTURE --out NEW_DIRECTORY --theme dark --expected-exe-sha256 SHA256 --expected-source-commit COMMIT
```

Requires Python 3, xterm with SIXEL, Xvfb, xauth, xdotool, xwd and the 10x20 bitmap font. Output contains original XWD frames, PNG conversions, VT slices and JSON evidence. It checks every transparent background pixel and every painted pixel inside the
content bounds of the last SIXEL per frame. Painted RGB values allow a two-unit
rounding tolerance; page-background RGB must match exactly. Empty or partially
missing raster output is rejected. Run dark, light and auto captures separately. This does not qualify Windows Terminal or guarantee all raster pixels and interactions.


The normal check requires seven recorded actions: resize from 112×40 to 32×24,
three Down keys, Home, resize back, then Quit. `--single` defaults to off and is
for first-frame diagnostics only, never release qualification. No Reader process
is started and no binary is rebuilt. Only the owned xterm child is terminated.
The output directory must be new; failures may leave partial evidence there.
`--help` needs no files, display or executable and writes nothing. Exit codes:
0 pass/help, 1 runtime, identity or pixel failure, 2 missing/invalid arguments.

On Ubuntu 24.04, the required packages are `xvfb xterm x11-apps xfonts-base xauth
xdotool`. The release job supplies the independently verified executable hash
and source commit, and checks that the retained binary matches `reader.exe`
inside the Windows portable archive. The PNGs are lossless conversions of actual
XWD framebuffer captures; the SIXEL decoder selects probes without drawing the
expected screen. This checks reference-terminal rendering, not general Windows
Terminal compatibility or arbitrary terminal fonts.
