# Mathematical plot titles

`reader_plot_math` is an optional static C++23 adapter linking `reader_plots`
and `reader_math`. The generic sampled plot renderer has no math dependency.
Reader enables the adapter only when both native plot and math options are ON.

`prepareFunctionPlot` builds an owning plot scene and a measured mathematical
title. Reciprocal-quadratic titles use a stacked fraction; sine uses upright
`\sin`. The generated title replaces the plain title in plot options. The
header reserves room above the y-axis label, including in narrow viewports.

`Scene::render` renders both immutable scenes with the same background, copies
them into a bounded RGB24 output and seals only a complete image. The existing
RasterContext admits all three simultaneously live buffers on the same root;
peak storage is two full frames plus the small title raster. Temporary pressure
returns WOULD_BLOCK and releases all buffers. No budget limit is increased.
Cancellation is checked between rows. Sources, labels and font leases are owned.

Build `reader_plot_math_component_tests` for exact math-title pixel comparison,
resource-pressure cleanup, cancellation and ownership checks. See the
[sine example](../../samples/sine-plot.md) and [developer guide](../../docs/developers.md#optional-native-markdown-graphics).
