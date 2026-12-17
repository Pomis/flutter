# Flutter for Sink In

This is [Pomis’s fork of Flutter](https://github.com/Pomis/flutter). I use it to
work on Impeller performance for [Sink In](https://sink-in.app), an English
learning app with animated, engraved illustrations.

A single illustration can contain thousands of short strokes. Many stay still
while a few objects move. A glass navigation bar also samples a narrow strip
of the scene behind it. These workloads led to three changes in the engine.

[Compare this fork with upstream master](https://github.com/flutter/flutter/compare/master...Pomis:master)

## What changes in Impeller

### Batch lines and polygons

A single call to `Canvas.drawRawPoints` could produce a separate draw for
every line segment. [LineFieldGeometry](engine/src/flutter/impeller/entity/geometry/line_field_geometry.cc)
combines compatible segments into one triangle strip. This works for
`drawPoints` and `drawRawPoints` in both line and polygon modes. Hairlines,
filters and other cases that require individual draws keep the original path.

In a profile build on a OnePlus 6, drawing 800 lines took **1.71 million
raster-thread instructions per frame**, down from 14.89 million.
[Upstream discussion #196981](https://github.com/flutter/flutter/issues/196981)

### Limit the backdrop a shader processes

The navigation bar occupies a small part of the screen. Its shader used to
process a full-screen blurred backdrop. The [runtime effect filter](engine/src/flutter/impeller/entity/contents/filters/runtime_effect_filter_contents.cc)
can now crop its input to the clip plus a sampling margin. The blur stays
aligned to the original pixel grid as the clip moves.

This is a fork-specific opt-in. Set floats 2 and 3, immediately after the
input size, to `-1e9` each. When the engine crops the input, it writes the
input origin into those slots. The shader must account for that offset and
handle the unchanged sentinel on stock Flutter. Only use this for shaders
whose sampling fits inside the 24-pixel margin.
[Upstream discussion #194832](https://github.com/flutter/flutter/issues/194832)

### Keep frequently drawn meshes in GPU buffers

[The mesh cache](engine/src/flutter/impeller/display_list/dl_vertices_geometry.cc)
lets Impeller reuse prepared vertex and index buffers when the same
`ui.Vertices` object is drawn again. This saves the raster thread from
converting the same colors and packing the same geometry every frame.

The cache accepts colored triangle meshes with at least 128 vertices,
no texture coordinates and `BlendMode.dst`. It keeps up to 32 entries and
8 MiB of buffer data per rendering context. Recreating an identical
`ui.Vertices` object every frame misses the cache.

## Measurements from the app

These results come from the Flutter 3.50.0 release build used for the
experiment on a OnePlus 6 running OpenGL ES. Both builds included line
batching and clipped shader inputs. Only the mesh cache changed.

| Workload | Raster CPU per frame before | With mesh cache |
| --- | ---: | ---: |
| 20,000 vertices reused each frame | 2.92 ms | 1.87 ms |
| 20,000 vertices recreated each frame | 3.28 ms | 3.17 ms |
| *Fill up* illustration | 5.41 ms | 4.74 ms |
| *Verge on* illustration | 5.44 ms | 4.84 ms |

Each value is the median of four runs, with 60 warm-up frames and 300
measured frames per run. Frame rates stayed near 58–60 fps on the 60 Hz
display. These numbers measure raster-thread CPU time on that device.
The current master branch, Metal and Vulkan need separate measurements.

## Build the fork

The commits on `master` sit on top of [flutter/flutter](https://github.com/flutter/flutter).
To try them, follow the [engine setup guide](docs/engine/contributing/Setting-up-the-Engine-development-environment.md)
and [build a local engine](docs/engine/contributing/Compiling-the-engine.md)
from this checkout. Running the Flutter tool with its default downloaded
engine will skip the local C++ changes.

[Flutter documentation](https://docs.flutter.dev/) · [License](LICENSE)
