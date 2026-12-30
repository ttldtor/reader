# Native chemistry (experimental)

Enable `READER_ENABLE_NATIVE_CHEMISTRY=ON`. The default is OFF. This optional C++
component adds a bounded chemistry subset, not a TeX installation or a chemical
simulation engine. No JavaScript, external renderer or network access is used.

[The complete example](../samples/chemistry.md) contains water, the sulfate ion
and two benzene ring representations. A `math` fence accepts a single `\ce{...}`
command: `\ce{H2O}` or `\ce{SO4^2-}`. A `chemfig` fence accepts the six-edge ring
forms `*6(-=-=-=)` and `**6(------)`. The first draws three inset double bonds;
the second draws an aromatic circle. These fence names are Reader conventions,
not standard Markdown extensions. Syntax follows only the documented subset of
[mhchem](https://ctan.org/pkg/mhchem) and [Chemfig](https://ctan.org/pkg/chemfig).
Unsupported syntax remains literal source. Substituted rings accept one OH group
per distinct carbon vertex, up to six groups; other substituents remain source.

Element labels use the selected formula font's upright face. The shared math
component places counts and charges; ring geometry and measured label size survive
width changes while multiple OH bonds can compact. A block which cannot fit retains source rather than dropping
atoms or changing connectivity. Background is the current reading paper.

`reader_chemistry` is a static library independent of Reader UI, files and SIXEL.
It parses formula bodies and ring structure input, then creates owning Portals
scenes under the supplied shared budget. Its dependencies are `reader_math` and
`portals::drawing`. Ordinary native math rendering remains independently optional.
Temporary admission failures and cancellation propagate; they do not silently
turn a supported graphic into source. Disabling chemistry excludes its source
files from the build and keeps the original Markdown readable.

## Focused checks

Build `reader_chemistry_component_tests`, `reader_portals_document_tests` and
`reader` in the same configured build. Run the chemistry component test and
`reader_portals_document_tests --native-graphics`. Then:

```powershell
python tests/chemistry_smoke.py --help
python tests/chemistry_smoke.py --exe BUILD/reader.exe --evidence-dir NEW_DIRECTORY
```

The smoke observes both themes at 80 and 32 columns, source fallback, scrolling
and resize. It retains actual VT and decoded SIXEL. Synthetic ConPTY captures do
not establish physical Windows Terminal pixel fidelity; native terminal replay
and retained provenance are described in the accompanying local test report.

## Captured examples

These are crops of actual XTerm pixels replayed from Reader output, not redrawn
text or molecules. Dark is on the left, light on the right; the individual
examples use a 32-column viewport with fixed 10x20 cells. This does not certify
physical Windows Terminal fonts or pixels.

![Water and sulfate, both themes](images/chemistry-formulas-themes.png)

![Two benzene representations, both themes](images/chemistry-rings-themes.png)

The animation shows the real 32-column mixed document: narrow reading, page
scroll, Home, source, then reading again, first dark then light. Durations aid
inspection and do not measure performance. No motion is interpolated.

![Chemistry scrolling and source round trip](images/chemistry-scroll.gif)

## Phenol: one hydroxyl branch

[The phenol example](../samples/phenol.md) uses `*6(-(-OH)=-=-=)` for alternating
double bonds and `**6(-(-OH)-----)` for the aromatic representation. One `(-OH)`
branch attaches to a carbon vertex; a branch after an edge belongs to its destination.
The branch follows the outward angle bisector. Reader retains its existing fixed
ring orientation; arbitrary Chemfig angles, nested groups and other substituents remain source.
Several OH groups on distinct vertices are supported as described below.

The bond connects to O, not H. On left-facing bonds the label reads HO so oxygen
stays next to the ring; this is the same hydroxyl group. Actual glyph metrics
place the upright label, preserve a clear gap at the bond end and include it in
the scene extent. Structural labels use the existing graphical-label font setting;
chemical composition blocks continue to use the formula font setting. Colors
follow the reading paper. Width rejection keeps source without distorting the ring.

Run `python tests/phenol_smoke.py --help` for the focused terminal scenario. It
checks three drawings and two fallbacks at 80/32 columns in both themes, scroll,
Home, source and resize, plus the user-facing sample. Captures contain actual
VT/SIXEL; synthetic capture alone does not establish physical terminal pixels.

### Captured phenol examples

Actual XTerm pixels replayed from Reader output, cropped through each case end;
dark on the left, light on the right, at 32 columns. No labels or bonds were
redrawn. Physical Windows Terminal font fidelity is outside this capture.

![Phenol in both ring styles and a left-facing orientation](images/phenol-themes.png)

The animation retains the real narrow viewport through page scrolling, Home,
source and reading. Its durations aid inspection and are not performance timings.

![Phenol scroll and source round trip](images/phenol-scroll.gif)

## Multiple hydroxyl groups

[The polyhydroxy example](../samples/polyhydroxy.md) shows adjacent groups
(catechol), 1,3 groups (resorcinol), opposite groups (hydroquinone), three groups
and all six vertices. Both alternating bonds and the aromatic circle are accepted.
The notation still uses `(-OH)` after the edge ending at the substituted vertex:

```chemfig
*6(-(-OH)=(-OH)-=-=)
```

Each distinct OH consumes one item in addition to the six ring vertices. At most
one group is admitted per vertex; an initial branch and a closing-edge branch
refer to the same vertex and cannot both attach OH. Duplicate, nested and
non-OH branches keep source. These drawings illustrate the accepted notation;
Reader does not infer a compound, check stability or simulate chemistry.

Every label uses the same measured O/H layout as phenol. The full bounds include
all branches before one common translation is applied. If the normal drawing
exceeds the viewport, a bounded compact layout shortens only the external OH
bonds. Ring size, upright font size, stroke width and connectivity are preserved.
Each candidate checks label/bond separation before a scene is created. The normal
layout remains unchanged when it fits. No raster is scaled or clipped; if even a
readable compact layout cannot fit, source is retained.

`python tests/polyhydroxy_smoke.py --help` describes the focused scenario: six
supported examples and three fallbacks at 80/32 columns in both themes, followed
by mixed-document and shipped-sample scrolling, Home, resize and source round trips.
The existing chemistry and phenol scenarios remain separate regression coverage.

### Captured multiple-group examples

Native XTerm pixels replayed from actual Reader VT/SIXEL; dark left, light right,
32 columns. Cropping and placement only; molecules and text are not redrawn.
Physical Windows Terminal font/pixel identity is outside this capture.

Both the 32-column and 80-column captures show all six supported cases rendered
with the default face and fixed cell metrics. Opposite, three and six groups use
shorter external bonds in the narrow viewport. The usable reading width excludes
the frame and padding; unusually large fonts or smaller viewports may still
require source when no collision-free layout fits.

![All six OH structures rendered at 32 columns](images/polyhydroxy-themes.png)

![All six cases rendered at 80 columns](images/polyhydroxy-wide-themes.png)

![Narrow scrolling and source round trip](images/polyhydroxy-scroll.gif)

Animation durations aid inspection and are not performance measurements.
