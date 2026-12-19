# GPU development and 2D graphics

## GPU diagnostics

Run these commands from the repository root with a built Gyr compiler.

```sh
build/gyr gpu info
build/gyr gpu info --shader-engine spirv
GYR_GPU_FRAME=2 build/gyr run --gpu-debug test/gpu/advanced
GYR_GPU_RESOURCES=1 build/gyr run --gpu-debug bench/gpu
```

The probe opens a device without a window. On macOS, the default is Metal. The second command uses Vulkan through MoltenVK on macOS and native Vulkan on Linux and Windows. Select `cpu_lanes` for compute on the CPU. The Vulkan adapter chosen for a window can differ if presentation support is required.

- `gpu.capabilities(&dev)` returns the selected adapter's name, limits, sample mask, timestamp support and available hardware identifiers. Zero means unknown for unsupported numeric fields. Memory is the recommended working set on Metal and the sum of device-local heaps on Vulkan. Neither measures free memory.
- `gpu.adapters(&dev)` lists up to eight physical devices on Vulkan, with a selected index and a truncation flag. Metal reports its system default. CPU lanes reports a single software device.
- `gpu.supports_format(&dev, gpu.Format.F16x4)` checks the usage required by `gpu.texture`. Query it at setup, since Metal makes a small probe allocation. `gpu.supports_samples(&dev, 4)` checks the sample count. Allocation and pass setup can still fail.

Use `--gpu-debug` with `build` or `run` to check buffer usage, index ranges, device handles, texture transfers, attachments and sample counts. Invalid operations with a boolean result report the cause and return false. Infallible operations report the cause before trapping. Named passes return a `PassError` in all builds.

### Inspect a frame

Try the first 11 frames of the Metal draw test with shortened resource IDs.

```sh
build/gyr gpu inspect lib/gpu_inspector/demo.trace
```

Frame 11 shows a 64-byte texture upload and a draw. Select the draw to inspect its arguments. Press Tab to see the six live resources, or press Left to compare the previous frame.

To capture your own frames, run an application with tracing enabled. In a second terminal, open the log while the app runs or reopen it later.

```sh
GYR_GPU_FRAME=all GYR_GPU_RESOURCES=1 build/gyr run --gpu-debug examples/plasma 2>build/plasma.log
```

```sh
build/gyr gpu inspect build/plasma.log
```

The inspector follows new commands and resets when the file is truncated. Use Left and Right to pause on a frame, Space to resume live updates, and Tab to switch between commands and live resources. Select a row to see its arguments. Ctrl+F or Cmd+F filters the current list. Escape clears the filter. The command strip shows event order and type. Segment widths do not measure time.

For a reproducible snapshot without opening a window, render one frame to PNG. This still requires a working Metal or Vulkan device.

```sh
GYR_GPU_FRAME=2 GYR_GPU_RESOURCES=1 build/gyr run --gpu-debug test/gpu/advanced 2>build/advanced.log
build/gyr gpu inspect build/advanced.log --headless build/advanced.png
```

The viewer keeps the latest 32 frames, up to 192 commands per frame, 224 bytes of text per command and 4,096 live resources. Check the status bar for dropped records, malformed lines and evicted frames. A dropped resource record can make memory totals incomplete. The file itself keeps growing during capture. Prefer a single frame when tracing a long session.

With `--gpu-debug`, set `GYR_GPU_FRAME` to `all` or a positive frame number. Each device counts from one. The trace goes to stderr, including named shader bindings, dispatch sizes, draw arguments, texture handles and sizes, attachment formats, pass boundaries and upload bytes. Format numbers are native to the backend. The summary counts explicit passes. For example, the second frame of the advanced test includes a depth-only pass, a clear of two color targets and a clipped draw. Use `gyr prof --gpu` separately to measure timings, since printing a trace affects CPU performance.

For a smaller region in any build, call `gpu.inspect_begin(&mut dev)` before recording and `let stats = gpu.inspect_end(&mut dev)` after the last command of interest. The returned counters are `passes`, `draws`, `dispatches`, `bindings` and `uploaded_bytes`. The trace describes CPU commands. Use `gpu.read_texture` after completion or `gpu.capture` for pixels.

With `GYR_GPU_RESOURCES=1` and `--gpu-debug`, stderr also records public buffer, texture and sampler ownership events by device and handle across frames. Sizes describe buffer storage and logical texture payloads including mip levels. Samplers report zero. The dashboard shows live and peak bytes since the start of the log, and charts the last 256 ownership changes. Releasing or retiring a resource removes it from the live total. The resource view reflects the last record read, even when viewing an earlier frame. Internal allocations, driver padding and the delay from retirement to physical reclamation are excluded.

## Live shader editing

Run the watcher in one terminal and the example in a second from the same directory. Both use the native host's default shader engine.

```sh
GYR="$PWD/build/gyr" tools/watch-shaders.sh examples/plasma build/live
```

```sh
build/gyr run --host native examples/plasma -- "$PWD/build/live/plasma.gsh"
```

Edit the final color in [the plasma example](../examples/plasma/src/main.gyr) and save. The watcher checks the project when Gyr source or manifest contents change. It polls once a second. Pass additional library directories after the output directory to watch them too. For Vulkan on a Mac set `GYR_SHADER_ENGINE=spirv` for the watcher and add `--shader-engine spirv` to the run command.

For an editor's save hook, use `gyr check --emit-shaders DIR PROJECT` with an existing directory. Each successfully checked Metal or Vulkan shader loaded by the application is published atomically as `NAME.gsh` or `MODULE.NAME.gsh`. A compile error leaves existing files alone. Use the same compiler, host and shader engine as the running application. Only load your own trusted build outputs.

Call `sh.reload(path)` on a mutable loaded shader between frames, before binding anything. It returns true when the program was replaced. Bind all resources again on success. A missing, unchanged, incompatible or damaged file leaves the current program in place. The interface check covers binding types, nested struct layouts, sampled versus storage textures, stage signatures and workgroup dimensions. Changing the interface requires an application rebuild. Reload is unavailable while recording and on CPU lanes.

Use the updated handle after a successful reload. Old copies cannot draw or dispatch with the retired program. Up to the first 256 programs loaded per device support repeated reloads. A successful Vulkan replacement waits for previous GPU work before freeing the old program. Graphics pipeline creation still occurs on first draw, so driver errors at that point can still fail the draw.

## 2D renderer

Add `gfx = { lib = "gfx" }` to the project's `[deps]`. The [renderer overview](stdlib.md#libgfx) covers window setup, colors and the frame loop. The examples below assume an open renderer `r`.

## Vector paths

Build a path once and draw it at any position. Coordinates are in the same space as the renderer, with positive Y pointing down.

```gyr
use gfx
use gfx.path

var p = path.new()
path.move_to(&mut p, 0.0, 20.0).unwrap()
path.quad_to(&mut p, 16.0, -20.0, 32.0, 20.0).unwrap()
path.cubic_to(&mut p, 24.0, 24.0, 8.0, 24.0, 0.0, 20.0).unwrap()
gfx.fill_path(&mut r, &p, 60.0, 40.0, gfx.rgb(0x10736F)).unwrap()
gfx.stroke_path(&mut r, &p, 60.0, 40.0, 1.5, gfx.rgb(0x163446))
```

A `move_to` starts a contour. Use `line_to` for straight edges and `close` to stroke the closing edge. Fills close contours implicitly. Reverse a contour's winding to cut a hole. Stroke segments have round ends and overlap at their joins, which can darken translucent strokes. The outline supports 16,384 points, including control points. Construction returns a font outline error on overflow. Reuse storage with `path.clear`.

The renderer caches each fill as one coverage mask in the glyph atlas at the current camera scale. Color and position can change without another rasterization. Masks fit the rasterizer's 256 texel limit per side, so very large fills lose detail. `path.coverage` takes an explicit density and a caller-owned byte buffer for CPU-only use. It returns an error for an oversized bitmap.

## SVG icons

```gyr
use gfx.svg.draw as svg

let source = "<svg viewBox='0 0 16 16'><path fill='#064' d='M1 8L8 1 15 8 8 15Z'/></svg>"
svg.icon(&mut r, source, 12.0, 8.0, 32.0, 32.0).unwrap()
```

The icon fits centrally inside the rectangle with its aspect ratio preserved. Drawing changes and restores the camera, which flushes pending batches. The reader accepts a flat SVG with a viewBox or numeric width and height, paths, lines, circles, ellipses, rectangles, polygons and polylines. It supports absolute and relative M, L, H, V, Q, T, C, S, A and Z commands. Elliptical arcs become cubic curves. Supported attributes include fill and stroke (`#rgb`, `#rrggbb`, `black`, `white`, `none`), stroke-width and opacity. Shapes inherit these settings from the root element.

Use simple icon assets. Groups, gradients, text, transforms, CSS, rounded rectangle corners and external resources are outside this subset. Unknown attributes can be ignored. An unsupported element returns an error and previously emitted shapes remain in the frame. To validate before drawing, iterate `gfx.svg.open` and `gfx.svg.next` with reusable path storage. To load just a path's `d` attribute, call `gfx.svg.data(&mut p, bytes)`.

## Sprite atlas

`gfx.sprites.new(w, h)` creates an append-only row packer, with each dimension between 3 and 8192. Allocate a separate zeroed RGBA8 buffer of exactly `w * h * 4` bytes. Each successful `sprites.insert(&mut packer, &mut pixels, width, height, rgba)` returns a `Region` identifying the original image, surrounded by a one-texel duplicate border. Insert taller images first to minimize wasted row space. Failed insertions leave the packer and pixels unchanged.

Upload the buffer once with `gpu.fill` into a matching U8x4 texture. Draw each sprite with `gfx.draw_region(&mut r, &texture, &region, x, y, width, height, tint)`. Consecutive regions share a texture binding. The caller owns the texture and releases it after use.

## Text fallback

`gfx.shape.line_fonts(&faces, size, bytes, direction, &mut run)` shapes text with an ordered list such as `let faces: [&font.Font; 3] = [&body, &symbols, &cjk]`. It returns the width. Each glyph's `face` indexes that list. `gfx.text_fonts(&mut r, &faces, size, x, baseline, bytes, color)` shapes and renders and returns the ending pen position. Both functions return `None` if the list is empty or longer than 256 faces. Missing glyphs use the primary face's missing glyph. Latin, Hebrew and Arabic substitutions are selected per contiguous script and face. Variation selectors stay with the preceding character without selecting alternate glyph variants.

## Blur and composition

Load `let sh = post.filter.load(&mut dev)` from `gfx.post` and allocate a linear clamp sampler once. Use linear-light, premultiplied RGBA render targets. Call `gfx.end` to flush a pending renderer batch before running the effects.

```gyr
assert(post.blur(&mut dev, sh, &smp, &scene, &scratch, &blurred, 1.0))
assert(post.over(&mut dev, sh, &smp, &blurred, &overlay, &scratch, 0.75))
```

Blur uses a separable five-tap binomial filter with sample spacing in texels. All three textures must have equal dimensions. Scratch must differ from input and output, which can coincide. Composition places the second image over the first with the given opacity. Its output must differ from both inputs. Both helpers return false for invalid target combinations and restore the window target after each successful pass. Present or submit before reading the output. The caller retains the sampler and texture lifetimes.

## Frame counters

Call `gfx.stats(&r)` after `gfx.end` to read quads, draw calls, dropped operations, largest flushed batch, texture changes, mask cache hits and misses, and bytes uploaded to the mask atlas. Counters reset on `gfx.begin`. GPU effects issued directly through `post` are outside the renderer's counters. Use `gyr prof --gpu` for stage timings.

Run `./test/run.sh gfx` to exercise the CPU tests and the available GPU checks. The latter read back an offscreen scene on Metal and on MoltenVK when available.

## Why a batch ended

After `let s = gfx.stats(&r)`, the fields `s.batches.texture`, `blend`,
`camera`, `target_size` and `end` count draws caused by each operation.
Their sum is `s.draws`. Empty flushes contribute nothing. A batch of
shapes, text and paths can share its first sprite's texture. Changing to
a different texture after that sprite starts a new batch, preserving draw
order. `s.texture_changes` also counts changes that cost no draw.
`s.clip_changes` counts successful clip pushes and pops. Each quad stores
its own clip, so a clip change alone never ends a batch.

## Streaming texture regions and retiring resources

Use `gpu.upload_region` to update a texture between draws in command order.
The source is copied before the call returns. Reuse its memory immediately.
Supply tightly packed rows from the top of the rectangle, with the same
texel format as the texture. Depth uploads are unsupported.

```gyr
let mask = gpu.texture(&dev, 16, 16, gpu.Format.R8).unwrap()
var pixels: [u8; 256] = [255; 256]
gpu.upload_region(&mask, &mut dev, 0, 0, 16, 16, &pixels)
// Record the draws that sample the mask here.
gpu.retire_texture(&mut dev, mask)
gpu.finish(&mut dev)
```

Call `gfx.end` first if queued quads must see the **previous** texture
contents. Use `gpu.finish` or `await gpu.submit` before reading the result
back. Immediate `gpu.fill` and `gpu.fill_region` remain useful during setup.
Keep immediate writes separate from pending GPU work on the same texels.

After the final recorded use, `gpu.retire(&mut dev, buffer)`,
`gpu.retire_texture(&mut dev, texture)` and
`gpu.retire_sampler(&mut dev, sampler)` consume the resource. Switch away
from a render target before retiring it. Use the owning device. Metal
command buffers retain their resources. Vulkan keeps retired objects until
the frame fence completes, including commands sent by `gpu.flush`. If
the per-frame queue of 128 objects fills, Vulkan submits the pending work
and waits once to reclaim the batch. Cached framebuffers and internal
attachments also count toward this bound.

Vulkan groups up to 64 disjoint updates to one texture per copy command
and shares the frame's mapped ring with uniform data. Changing the
destination, overlapping a prior update or growing the ring splits the
copy. Metal batches consecutive uploads in a blit encoder. The renderer
still writes disjoint Metal glyph slots directly into shared memory.

### Measuring uploads

Run `gyr run --shader-engine spirv bench/gpu` or select `msl` on macOS.
The benchmark verifies updated texels and measures 20 frames after three
warm-up frames. Each figure below is a mean per frame including completion,
from one Apple M5 run. The atlas workload isolates transfers from glyph
rasterization. The buffer workload allocates and frees unused buffers and
does not measure overlap with rendering.

| Workload | Vulkan through MoltenVK | Metal |
|---|---:|---:|
| 256 disjoint 16×16 R8 updates, immediate | 80.62 ms | 0.027 ms |
| Same updates, queued | 1.69 ms | 1.66 ms |
| 64 transient buffers, release | 1.79 ms | 0.088 ms |
| Same buffers, retire | 0.59 ms | 0.089 ms |

Driver, device and load affect the results. The queued path also supports
overwriting texels sampled earlier in the frame, which direct CPU writes
to a shared Metal texture cannot safely do.

## Named render passes

Use `gpu.begin_pass` when a group of draws shares attachments, a clear color and a sample count. Begin records the clear immediately, even for a pass with no draws. Load shaders before starting the pass. Use the same device for the shader and the pass.

```gyr
let colors: [&gpu.Texture; 1] = [&scene]
var spec = gpu.color_pass("scene", &colors)
spec.clear = [0.02, 0.03, 0.05, 1.0]
if gpu.supports_samples(&dev, 4) {
    spec.samples = 4
}
let pass = gpu.begin_pass(&mut dev, spec).unwrap()
// Bind and draw with the loaded shader here.
gpu.end_pass(pass)
```

The constructors return a `gpu.Pass`. By default they clear to opaque black, use one sample and start with the whole target visible.

- `gpu.color_pass(name, &colors)` takes up to four distinct color textures. Each must belong to this device and have matching dimensions. The fragment outputs follow the order of the slice. Set `spec.depth = Some(&depth)` for a matching readable Depth32F attachment.
- `gpu.depth_pass(name, &depth)` selects only the depth texture. A draw must enable depth testing to write its depth.
- `gpu.window_pass(name)` selects the drawable. An empty color list with no depth texture also selects the window.

Set `spec.load = gpu.Load.Keep` to preserve an earlier pass. Multisampling uses temporary attachments and resolves to the color textures. It requires `Load.Clear` and automatic depth. For a clipped draw, declare the pass with `var` and use `gpu.pass_scissor(&mut pass, x, y, w, h)` or `gpu.pass_viewport(&mut pass, x, y, w, h)`.

Call `gpu.validate_pass(&dev, &spec)` to check the descriptor without changing the device. Both validation and begin return a `gpu.PassError` on invalid attachments. Use `gpu.describe_pass(e)` for the explanation. With `--gpu-debug`, a rejected begin also prints the pass name and cause. The CPU-lanes engine can validate descriptors but does not render.

A successful begin returns an affine `gpu.RenderPass`. End it exactly once before opening another pass, submitting or presenting. End detaches the textures, selects the window and restores the previous clear color, load mode, sample count, viewport and scissor. It does not submit. Keep the textures alive through their last draw and retire them after ending the pass, or release them after the frame completes. The compiler tracks the device borrow. It cannot track every texture referenced through the color slice.
