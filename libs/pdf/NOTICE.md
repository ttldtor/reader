# Standard PDF font advance measurements

The renderer uses original geometric outlines. No Adobe or installed font outlines
are included. `src/fonts_metrics.hpp` adapts only printable ASCII advance widths
from eight Adobe AFM files for Helvetica and Times variants. Courier uses its
standard fixed advance of 600/1000 em. Modification: all AFM data except those
advance widths is omitted. Geometric glyph shapes are approximations, and are not
font-program substitutes that reproduce the original typeface.

Source mirror: https://github.com/matplotlib/matplotlib/tree/81d405f87606faa810220dc0917f46213a65e9cd/lib/matplotlib/mpl-data/fonts/pdfcorefonts

Original copyright notices (preserved verbatim):

```text
Comment Copyright (c) 1985, 1987, 1989, 1990, 1997 Adobe Systems Incorporated.  All Rights Reserved.
Notice Copyright (c) 1985, 1987, 1989, 1990, 1997 Adobe Systems Incorporated.  All Rights Reserved.Helvetica is a trademark of Linotype-Hell AG and/or its subsidiaries.
Comment Copyright (c) 1985, 1987, 1989, 1990, 1993, 1997 Adobe Systems Incorporated.  All Rights Reserved.
Notice Copyright (c) 1985, 1987, 1989, 1990, 1993, 1997 Adobe Systems Incorporated.  All Rights Reserved.Times is a trademark of Linotype-Hell AG and/or its subsidiaries.
```

The complete original README follows (trailing whitespace normalized; wording and punctuation unchanged):

```text
Font Metrics for the 14 PDF Core Fonts
======================================

This directory contains font metrics for the 14 PDF Core Fonts,
downloaded from Adobe. The title and this paragraph were added by
Matplotlib developers. The download URL was
<http://partners.adobe.com/public/developer/font/index.html>.

This file and the 14 PostScript(R) AFM files it accompanies may be used, copied,
and distributed for any purpose and without charge, with or without modification,
provided that all copyright notices are retained; that the AFM files are not
distributed without this file; that all modifications to this file or any of
the AFM files are prominently noted in the modified file(s); and that this
paragraph is not modified. Adobe Systems has no responsibility or obligation
to support the use of the AFM files.
```
