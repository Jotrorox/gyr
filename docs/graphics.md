# 2D assets, post-processing and rendering counters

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
