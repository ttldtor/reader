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

`parsePlot` and `prepareFunctionPlot` provide a deliberately limited frontend
for `y=1/(1+x^2)` and `y=sin(x)` with optional `x=min,max`. Input is at most 4096 bytes and
endpoints are bounded to [-1000,1000]. The function is evaluated into a finite
point buffer; it is not a general expression evaluator. The finite-area caption
uses atan(max)-atan(min), while the full real-line area is pi. The curve itself
is a sampled visual approximation. Sine uses signed area cos(min)-cos(max),
with fill above and below zero. At least eight samples per radian are required;
a domain exceeding the fixed 513-point admission remains readable source.
`showTitle` and `headerHeight` allow an independent caller to supply a title.

Build Reader with `READER_ENABLE_NATIVE_PLOTS=ON` to enable its experimental
`plot` fence. Source builds default to OFF. An independent consumer can find
`PortalsDrawing`, add this directory with `add_subdirectory`, and link
`reader_plots`; no other Reader component is required.

[The mixed Markdown example](../../samples/integral-area.md) combines the graph
with native integral notation. [The developer guide](../../docs/developers.md#optional-native-markdown-graphics)
describes component/provider/terminal checks.
