# Flutter for Sink In

I maintain this [Flutter fork](https://github.com/Pomis/flutter) for
[Sink In](https://sink-in.app), an English learning app with animated,
engraved illustrations. The engine draws thousands of short strokes per frame.
It also saves Vulkan pipelines early enough for the next launch to reuse
them after a short session on the Redmi 15C.

Line batching and mesh reuse work with existing Flutter drawing APIs.
The backdrop optimization requires a compatible shader. The native stroke
renderer is experimental and requires an explicit Android integration.
The early pipeline cache save targets one Redmi 15C configuration.
Android apps can opt into three additional startup changes.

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
When the margin extends past a texture edge, the Gaussian filter trims
whole texels from its padded output grid. This keeps the original edge
sampling while reducing the area drawn in all three blur passes.

This is a fork-specific opt-in. Set floats 2 and 3, immediately after the
input size, to `-1e9` each. When the engine crops the input, it writes the
input origin into those slots. The shader must account for that offset and
handle the unchanged sentinel on stock Flutter. Only use this for shaders
whose sampling fits inside the 24-pixel margin.
[Upstream discussion #194832](https://github.com/flutter/flutter/issues/194832)

Shaders that can sample the scaled blur texture directly can also set
floats 4 and 5 to `-2e9` each. For a compatible axis-aligned blur the
engine skips the full-resolution copy, uses linear sampling and writes
the physical pixels per texel to this pair. Convert local fragment
coordinates to physical pixels by multiplying by the scale and adding
the input origin. Use unit scale if the marker is unchanged. The original
clipping opt-in alone keeps the full-resolution intermediate.

### Reuse the blur while the foreground animates

A single ungrouped backdrop with both markers can keep its cropped Gaussian
texture across frames. The renderer compares drawing commands up to the
backdrop, including nested pictures, transforms, clips and the blur settings.
It fills a separate texture on the second matching frame and can reuse it
from the third frame. The runtime shader and the foreground still draw with
their current uniforms. The normal backdrop copy stays in place.

Each rendering context holds at most one texture of up to 262,144 texels
and the preceding display list if its recorded size fits within 1 MiB.
The recorded size excludes external resources. Scrolling, changing the
input, resizing the target or clearing the render target cache invalidates
reuse. Images, runtime color sources and earlier save layers in the drawing
prefix disable reuse.

### Retain the resolved background behind glass

Defining `SINK_IN_GLASS_RESOLVE=1` for the engine build enables a more
memory-intensive variant. Apply the define to both the display list and
Impeller targets. The default is off. On complete frames with a picture-only
background the renderer can retain the resolved root color texture alongside
the Gaussian result. A hit draws that texture before replaying root clips
and the current foreground. This skips painting the background pictures
and capturing a new backdrop. The full-screen textured draw remains.

The extra texture is capped at 3,145,728 pixels, up to 12 MiB at four bytes
per pixel. A change to the input drops the entry. Partial redraws, root
spatial indexes and render paths that can overwrite the resolve are excluded.

### Keep frequently drawn meshes in GPU buffers

[The mesh cache](engine/src/flutter/impeller/display_list/dl_vertices_geometry.cc)
lets Impeller reuse prepared vertex and index buffers when the same
`ui.Vertices` object is drawn again. This saves the raster thread from
converting the same colors and packing the same geometry every frame.

The cache accepts colored triangle meshes with at least 128 vertices,
no texture coordinates and `BlendMode.dst`. It keeps up to 32 entries and
8 MiB of buffer data per rendering context. Recreating an identical
`ui.Vertices` object every frame misses the cache.

### Draw tapered strokes and hatching on Android

The experimental stroke renderer lets the app send centerline samples,
widths and colors instead of building a triangle mesh in Dart. Impeller
[generates the grid](engine/src/flutter/impeller/tessellator/tapered_strokes.h)
directly in mapped buffers. For color-only strokes with `BlendMode.dst`,
each vertex uses 24 bytes for position and premultiplied color. Textured
strokes keep their texture coordinates. Ordinary Flutter meshes keep
their existing layout.

The [Android exports](engine/src/flutter/shell/platform/android/android_exports.lst)
are private to this fork. V1 writes the reference grid into caller-provided
arrays. V2 stores a packed batch in a fresh, one-point `ui.Vertices` wrapper
before its first draw. V3 also accepts a straight hatch command with a
radial weight profile. The [display list](engine/src/flutter/display_list/dl_vertices.cc)
owns the samples until the last draw releases them.

Apps using the [native entry points](engine/src/flutter/lib/ui/painting/vertices.cc)
should check symbol availability and Impeller support, and keep a Dart
fallback for stock engines and unsupported batches. No existing
`Canvas.drawVertices` call opts into this path automatically.

### Save Vulkan pipelines during short sessions

On the Redmi 15C (model `25078RA3EE` with `Mali-G52 MC2`), a short session
can end before the regular save at frame 50. If the [pipeline cache](engine/src/flutter/impeller/renderer/backend/vulkan/pipeline_cache_vk.cc)
starts empty or the driver rejects its contents, Impeller posts one extra
save to a worker when it acquires the second surface frame, provided a
pipeline has been created. The next launch can reuse the saved pipelines.

The [save schedule](engine/src/flutter/impeller/renderer/backend/vulkan/pipeline_library_vk.cc)
preserves periodic and swapchain teardown saves. A restored nonempty cache
skips the extra write. Other devices keep their existing behavior.

## Android startup options

These three options are off by default. The Android embedding passes the
first as an engine flag and the other two as Dart entrypoint arguments.

- `--prewarm-vulkan-device` starts [Impeller backend selection](engine/src/flutter/shell/platform/android/android_context_dynamic_impeller.cc)
  on a worker. The first dynamic context with matching settings can reuse
  the result. The worker needs neither a window nor a surface.
- `--merge-after-render` keeps Dart on its dedicated UI thread until the
  first render submission. In Android release builds using `mergeAfterLaunch`,
  the [engine](engine/src/flutter/shell/common/engine.cc) then schedules the
  handoff to the platform thread. A two-second fallback handles launches
  that never submit a frame.
- `--boost-startup-ui` works only with the deferred handoff. The engine
  requests a nice value of `-8` if that would raise the UI thread's priority.
  It attempts to restore the previous value at handoff or engine teardown.
  Android can deny the request.

## Build the fork

The commits on `master` sit on top of [flutter/flutter](https://github.com/flutter/flutter).
To try them, follow the [engine setup guide](docs/engine/contributing/Setting-up-the-Engine-development-environment.md)
and [build a local engine](docs/engine/contributing/Compiling-the-engine.md)
from this checkout. Running the Flutter tool with its default downloaded
engine will skip the local C++ changes.

## Verification

The [stroke tests](engine/src/flutter/impeller/tessellator/tapered_strokes_unittests.cc)
cover grid generation, rounded bounds and batch limits. The [display-list tests](engine/src/flutter/display_list/dl_tapered_strokes_unittests.cc)
check input ownership, validation and hatch expansion. The [canvas test](engine/src/flutter/impeller/display_list/canvas_unittests.cc)
checks that the compact layout stays separate from textured vertices.

Device experiments used Android arm64 builds based on Flutter 3.50.0.
The fork follows upstream `master`, so those builds and this branch can
differ. Building the fork does not change the engine bundled with an
existing app release.

[Flutter documentation](https://docs.flutter.dev/) · [License](LICENSE)
