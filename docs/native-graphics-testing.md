# Native graphics qualification

The regression matrix covers the bounded experimental grammar described in
[Markdown reading](markdown.md#optional-native-graphics-experimental). It does
not certify full LaTeX or Mermaid support. Run the existing component targets
from a build with native graphics and tests enabled.

Use a matching installed Portals and PortalsDrawing SDK as described in the [build guide](developers.md#optional-native-markdown-graphics). Configure the build with `-DREADER_ENABLE_NATIVE_MATH=ON`, `-DREADER_ENABLE_NATIVE_DIAGRAMS=ON`, `-DREADER_ENABLE_NATIVE_PLOTS=ON` and `-DREADER_BUILD_TESTS=ON`.

## Component checks

| CTest name | Coverage |
| --- | --- |
| `reader.math_component` | 180 face, size (12/24/48), palette and formula cases. Widths 160/300/720 preserve measured geometry and pixels when they fit; otherwise the result is LIMIT. Check for ink at raster edges. |
| `reader.diagrams_component` | 54 face, palette, label-family and width combinations. Chains have 2/3/6 nodes, unequal widths and quoted UTF-8 labels. Check measured ink and interior spacing, TB/TD and graph/flowchart equivalence, and the existing 44-node chain. |
| `reader.plots_component` | 192 cases across tan(x), 1/(x-0.125), sqrt(x) and log(x), three faces, two palettes, widths 300/720, shading on/off and point limits 17/default. Check antialiased style layers, omitted spans, domain and warning annotations. |
| `reader.plot_math_component` | Compare complex mathematical titles against independently prepared expected pixels with separate label and math faces. Oversized titles must return LIMIT. |

For coarse plot fixtures, hand-authored omitted spans must contain no curve ink
even with shading off. Dense cases check bands near poles and domain boundaries,
visibility and shading. The warning is checked against `Unproven spans omitted`.
These checks do not establish numerical quadrature accuracy for captions.

For example, in PowerShell, set the build directory to an existing configured
build. Cases run in the four existing test executables, which share the production libraries.

```powershell
$build = 'BUILD'
cmake --build $build --target reader_math_component_tests reader_diagrams_component_tests reader_plots_component_tests reader_plot_math_component_tests
ctest --test-dir $build -R '^reader\.(math|diagrams|plots|plot_math)_component$' --output-on-failure
```

## Reader transport

```powershell
python tests/native_graphics_smoke.py --help
python tests/native_graphics_smoke.py --scenario matrix --exe BUILD/reader.exe --evidence-dir NEW_DIRECTORY --theme both
python tests/native_graphics_contract_tests.py
```

Use a new evidence directory. `--conpty-dll PATH` optionally selects an
existing ConPTY runtime. The runner exits 0 for success or help, 1 for runtime, assertion or I/O errors, and 2 for invalid arguments. Help needs no executable or evidence directory.
It retains VT, decoded SIXEL images, text/input traces and JSON results.
The checked-in [mixed fixture](../tests/fixtures/native-graphics/complexity.md)
contains 12 supported and 3 unsupported cases per theme. Unsupported cases retain
source without SIXEL. The mixed document is paged at 32×24 with Home, source
switching and resize checks. Offline checks cover LF and CRLF inputs.
Synthetic transport captures do not establish physical Windows Terminal pixels.

## Boundaries

Diagrams support linear rectangular chains in LR/TB/TD. Branches, cycles and
other shapes fall back to source. Matrices, chemistry, multiple curves and full
LaTeX/Mermaid are outside this qualification. Fallback does not implement them.
Existing pre-cancel checks do not prove deterministic cancellation
during an operation. Limits remain unchanged.

## Diagram label centering

The component oracle checks visible ink centers independently of layout origins: three bundled faces, three font sizes, both palettes, three label families (short/long, ascenders/descenders, leading spaces and Cyrillic), three widths and LR/TB directions. Width limits are checked explicitly. A retained pre-fix library must fail the same centering oracle.

The [centering fixture](../tests/fixtures/native-graphics/centering.md) is exercised with `--scenario diagram-centering`: three label faces in both themes, wide horizontal and 32-column vertical layouts, scrolling, Home, source switching and resize. Decoded SIXEL borders and glyph ink are checked with a two-pixel transport tolerance. Component checks use a 1.5-pixel tolerance and exclude only the connector fringe within the unchanged padding.
