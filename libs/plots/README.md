# Native sampled plots

`reader_plots` is a static C++23 component using `portals::drawing`. It has no
Reader UI, Markdown, JavaScript or renderer-process dependency.

`preparePlot(span<const Point>, Bounds, Font, SourceBudget, Options)` accepts
finite points strictly increasing in x and inside finite increasing axes. It
creates labelled axes, a piecewise-linear curve and optional fill to zero.
Zero must lie inside the y range when fill is enabled. Data and labels are
borrowed only until preparation returns; the immutable scene retains copied
text, coordinates, font leases and budget credits.

`Options` controls pixel bounds, font size, point admission, colors and labels.
Point count is bounded to 4096, width to 1200 pixels, height to 800 pixels,
and each supplied label to 512 bytes. Labels and a drawable plot area must fit.
Sampling, tick buffers and derived command capacity are admitted on the shared
budget. A failure never publishes a partial scene. Cancellation is cooperative.

`parsePlot` compiles `y=expression` with optional `x=min,max` through the
independent `reader_expression` target. The expression is owned and bounded;
see its [grammar and limits](../expression/README.md). The two original function
forms retain their existing analytic area annotations. Other expressions use
a bounded sample buffer with an approximate signed area over finite pieces.
Undefined samples and intervals whose continuity cannot be established create
explicit segment breaks. `Point::breakBefore` also lets direct sampled-data
callers retain such gaps: neither line nor fill connects across one.

The sample cap remains 513. Sine's original frontend still requires at least
eight samples per radian; general expressions are sampled visual approximations
and cannot promise faithful arbitrary high-frequency capture. The y axis for
general expressions encloses sampled finite values and zero. `showTitle` and
`headerHeight` allow an independent caller to supply a mathematical title.

Build Reader with `READER_ENABLE_NATIVE_PLOTS=ON` to enable its experimental
`plot` fence. Source builds default to OFF. An independent consumer can find
`PortalsDrawing`, add this directory with `add_subdirectory`, and link
`reader_plots`; the expression directory must be added first; no Reader UI component is required.

[The mixed Markdown example](../../samples/integral-area.md) combines the graph
with native integral notation. [The developer guide](../../docs/developers.md#optional-native-markdown-graphics)
describes component/provider/terminal checks.
