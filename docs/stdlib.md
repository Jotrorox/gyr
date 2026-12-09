# Standard library and drivers

The standard library is stored in `std/` and ships alongside the `gyr` binary. Because Gyr compiles whole programs, unused modules add zero bytes to an image. Every package declares its required capabilities or tier so the compiler accepts or rejects it per target core.

## Core data, formatting, and encoding

### `std.bytes`

`std.bytes` handles binary serialization for `wire`-layout structs, endian integer conversions (`u16be`, `u32be`, `u16le`, `u32le`), `varint` coding, and stream framing.

- `to_bytes` views a `wire`-layout value as bytes with no copy on little-endian targets.
- `from_bytes` validates every enum tag, array length, and relative offset link before exposing the bytes as a typed value.
- `Framed` and `frame` apply COBS framing with a CRC-8 check so streams resynchronize on zero delimiters and drop corrupted frames.

### `std.collections`

`std.collections` provides containers built on inline arrays and data stacks without a heap allocator.

- `Ring` (Tier 0) is a fixed-capacity circular buffer.
- `BitSet` (Tier 0) stores packed boolean flags.
- `Pool(T, N)` and `Pool(T, N, gen)` (Tier 0 and up) provide reusable slot pools with optional 1-byte generation counters.
- `vec`, `heap`, and `map` (Tier 1 and up) provide vector helpers (insert, remove, retain, dedup, sort, searches, and `vec.sum`, which adds up any integer array in its own type and traps past it), a binary heap, and an open-addressed hash map over data-stack arrays. A `map` key is an integer, a `bool`, a byte string (`&[u8]`), or a struct, tuple, fixed array `[T; N]`, or fixed-mode enum (including `Option` and `Result`) of integers, `bool`s, and such composites (at most 64 scalars, an enum counting its tag plus its largest variant), such as `P { x: i32, y: i32 }`, `(i32, i32)`, or `enum Ev { Tick, Key(u8) }`. Composite keys are hashed and compared field by field, never by padding; an enum key is hashed and compared by its tag and then only its active variant's payload, so bytes left over from another variant never matter. Floats, fixed-point numbers, references, slices, and variable-mode enums (`Ev..`) cannot appear in a key.
- `set` (Tier 1 and up) is a hash set built on `map` (`[set.Slot<K>; >..]`, an alias of `[map.Slot<K, bool>; >..]`), taking the same keys. `insert` and `remove` report whether the set changed.
- `deque` (Tier 1 and up) is a growable double-ended queue over a `[deque.Slot<T>; >..]` ring that doubles in place, with amortized O(1) `push_back`, `push_front`, `pop_front`, and `pop_back`. It suits breadth-first search where `Ring` is too small.
- `jagged` (Tier 1 and up) stores a list of lists in CSR layout (an offsets array plus one flat items array) built by counting sort, since nested growable arrays are rejected by design.

### `std.fmt`

`std.fmt` splits formatting across tiers so logging fits inside an 8 KB microcontroller while host programs stay concise.

- Deferred logging (Tier 0) keeps format strings in a host-side `.fmt` table written beside the binary. The device sends only a 2-byte record ID and binary arguments over UART or USB-Serial-JTAG.
- Buffer and data-stack formatting (Tier 1+) formats integers, strings, fixed-point numbers, and `f32`/`f64` values (using Ryu tables in `std/fmt/ryu`) into caller-owned fixed slices (`fmt.write`) or growing data-stack byte arrays (`fmt.push`, `fmt.format_into`, and `fmt.buf`). Format placeholders support `{}`, hex (`{:x}`, `{:X}`), binary (`{:b}`), minimum width and zero padding (`{:8}`, `{:04x}`, `{:05}`), and decimal precision (`{:.2}`, `{:7.3}`). An argument that is a reference prints the value it refers to.
- Whole values: `{}` prints tuples `(1, 2)`, structs `P { x: 1, y: 2 }`, arrays and slices of other than `u8` `[1, 2, 3]`, `Some(3)`, `None`, `Ok(..)`, `Err(..)`, and enum variants `Dot`, `Circle(3)` or `Rect { w: 2, h: 5 }`, nested to `FMT_SHOW_DEPTH` (8) levels. The compiler writes each such argument at the call site as the literal pieces and leaf conversions that print it (a loop for an array, a match for an enum), so a program that prints no aggregate pays nothing. Integer specifiers apply to every integer inside (`{:x}` of `[255, 16]` is `[ff, 10]`). Fields private to another module are shown as `..`. `{:?}` prints the same, except that strings (`u8` arrays and slices) are quoted, with `"`, `\` and control bytes escaped. Affine values, unit quantities, and types that hold themselves through a reference cannot be printed whole, and the Tier 0 deferred logger takes only scalars.
- Host printing (Tier 3, `std/fmt/print.host.gyr`) exposes `fmt.print`, `fmt.println`, `fmt.eprint`, `fmt.eprintln`, `fmt.try_print`, and `fmt.try_println` directly over standard output and standard error, with empty `fmt.println()` for blank lines.
- Log decoding (`std/fmt/decode`) reads `.fmt` tables and binary log streams. On AArch64 hosts, Meson compiles `std/fmt/decode` with stage 0 `gyr` and links it directly into `gyr` for `gyr flash --monitor` and `gyr sim --log`.

### `std.encoding`

`std.encoding` implements JSON scanning and writing (`std/encoding/json`), TOML reading and writing (`std/encoding/toml`), and decimal-to-`f64` parsing (`std/encoding/num`) using compile-time power-of-five tables.

### `std.str`, `std.math`, `std.crc16`, `std.crypto`, `std.simd`, `std.cpu`, `std.build`

- `std.str` offers UTF-8 validation and iteration over `[u8]` slices, splitting (`split`, `split_str`, `lines`, `fields`, `split_once`), searching, trimming, and number parsing (`parse_u32`, `parse_i32`, `parse_u64`, `parse_i64`, `parse_hex`). `str.ints(s)` walks the whole numbers in a text with `str.next_int(&mut it) -> Option<i64>`, skipping the bytes between them: those of `"p=0,4 v=3,-3"` are 0, 4, 3, and -3, and a `-` counts as a sign only when no digit comes before it, so the range `"1-3"` holds 1 and 3. Like a `Split`, the walk is a view and a position and needs no data stack. Gyr has no heap-allocated `String` type.
- `std.math` and `std.crc16` provide pure f32 transcendentals (`sin`, `cos`, `sincos`, `tan`, `atan`, `atan2`, `asin`, `acos`, `exp`, `exp2`, `log`, `log2`, `log10`, `pow`, `hypot`), scalar helpers (`clamp`, `saturate`, `lerp`, `inv_lerp`, `remap`, `smoothstep`, `sign`, `fract`, `wrap`, `deg_to_rad`, `rad_to_deg`, `approx_eq`), `Vec2`/`Vec3`/`Vec4`, column-major `Mat4` (with Metal/Vulkan `[0, 1]` `perspective`, `ortho`, `look_at`, `invert`), `Quat` (with `slerp` and `to_mat4`), 2D/3D geometry and collision helpers in `math.geom` (`Rect`, `Circle`, `Aabb`, `Ray`, `point_in_rect`, `point_in_circle`, `recs_overlap`, `rec_intersection`, `circles_overlap`, `circle_rect_overlap`, `point_in_triangle`, `segments_intersect`, `point_in_aabb`, `aabbs_overlap`, `spheres_overlap`, `ray_box`, `ray_sphere`, `ray_plane`), deterministic `Rng` (`xoshiro256**`), CRC-16, and CRC-32 (accelerated on RP2040 and RP2350).
- `std.crypto` defines `Sha256`, `Aes128`, and `Rng` traits with software implementations and automatic dispatch to hardware engines in `std/hal/accel/`.
- `std.simd` defines `Simd(T, N)`, masks, shuffles, and reductions. `std.cpu` exposes `cpu.require(F)` and `cpu.has(F)` for `#[dispatch]` selection.
- `std.build` says what the build is: `build.DEBUG` is `true` in a debug build (`[target] opt = "debug"` in `gyr.toml`, or `gyr build`, `run` or `test` with `--debug`) and `false` otherwise. The compiler sets the constant, so a branch on it is folded away and a library's checks for its caller's mistakes cost nothing in other builds. `lib/gui` uses it to report an unbalanced `open`/`end` and the caps a frame ran into, to warn of a widget asked what pass 2 answers before pass 2 ran, and to turn its inspector on with F12.

## Concurrency and executors

### `std.exec`

`std.exec` contains both cooperative async executors and timer handling.

- `std/exec/micro` fits Tier 0 parts with up to 8 static stackless tasks, timer and flag waits, and round-robin polling.
- `std/exec/full` runs on Tier 1, Tier 2, and Tier 3 targets with wakers, a sorted deadline queue, `select`, `join`, `with_timeout`, `Watch`, task pools, and up to 3 priority levels via software interrupts.
- Select an executor with `--exec micro` or `--exec full`, or `[std] exec` in `gyr.toml`. For multi-core parts, `--exec N=micro|full` or `[core.N] exec` sets the executor for core `N`.

### `std.sync` and `std.thread`

- `std.sync` provides `Atomic<T>`, `Critical<T>`, `Queue`, `Spsc`, `Signal`, `Channel`, `Mutex`, and `Watch`. `Atomic` and `Critical` guard data shared between an interrupt handler and main code on one core. `Spsc`, `Channel`, and `Watch` may be marked `shared` to pass flat values across cores or host threads.
- `std.thread` (Tier 3) manages isolated `#[thread]` worker pools, typed cross-thread queues, `thread.spawn_contained` for fault-isolated workers, and `thread.blocking` for offloading blocking C calls.

## Networking, HTTP, TLS, and Wi-Fi

- `std.net` implements a Gyr TCP/IP stack (ARP, IPv4, ICMP, UDP, TCP state machine and retransmit timers, and DHCP) for Tier 2 microcontrollers. With 16 active TCP connections, `std.net` stays under 30 KB of RAM. On Tier 3 hosts, `std.net` exposes the same `TcpListener`, `TcpStream`, and `Udp` handles over operating system sockets.
- `std.http` provides an HTTP/1.1 request parser returning zero-copy views into a caller buffer, response writers, and keep-alive server loops.
- `std.tls` adds TLS 1.3 behind `[std] features = { net = ["tls"] }`, implementing ChaCha20-Poly1305, X25519, Ed25519, P-256, HKDF, HMAC, and SHA-512.
- `std.wpa` implements WPA2-PSK key exchange for ESP32-C3 Wi-Fi connections.
- `std.stream` defines shared async `Read` and `Write` traits used across serial ports, pipes, and sockets.

## Operating system, shaders, and programmable I/O

### `std.os`

`std.os` (Tier 3) wraps host manifests into typed modules for files (`os.file`, including one-shot `read_to`, `write_all`, `append_all`, `copy`, `rename`, `exists`, `is_file`, `is_dir`, scoped `with_open`/`with_create`, and formatted `file.print`/`file.println`), paths (`os.path`: `basename`, `dirname`, `ext`, `stem`, `is_abs`, `join`), directories (`os.dir`), memory maps (`os.mmap`), child processes (`os.process`, including `args`, `run`, and `output`), TCP and UDP sockets (`os.socket`), environment and arguments (`os.env`, including `arg_to`, `get_to`, `has`, `each_arg`, `cwd`, `chdir`), clocks (`os.clock`), standard I/O (`os.stdio`, including `read_line`, `read_all`, and `is_tty`), signals (`os.signal`), and top-level `os.strerror` and `os.exit`. Its wake layer supports `io_uring` and `epoll` on Linux, `kqueue` on macOS (AppKit's run loop, `os.runloop`, for a program that uses `std.win`), and IOCP on Windows.

### `std.gpu`, `std.shader`, and `std.program`

- `std.program` parses `program` blocks at compile time into a timed sequence AST for `std/hal/engines/pio` or `std/hal/engines/cpu`.
- `std.shader` parses `shader` blocks at compile time into a typed Lane Gyr AST and checks binding and varying types. Compute stages support 1D, 2D, and 3D workgroups (`workgroup N`, `workgroup (X, Y)`, `workgroup (X, Y, Z)` with `id: u32`, `simd<u32, 2>`, or `simd<u32, 3>`, dispatched with `groups = N`, `(X, Y)`, or `(X, Y, Z)`).
- `std.gpu` drives GPU devices, command queues, affine buffers, textures, render passes, and timestamp queries through `std/gpu/metal` (default on macOS), `std/gpu/vulkan` (Linux and MoltenVK), or `std/gpu/cpu` (CPU lanes). `gpu.clear_color(g, r, g, b, a)` sets the colour a pass that clears is cleared to, for the window's image and a target texture alike (black until set). `gpu.srgb(g)` makes the window's images sRGB (Metal's `BGRA8Unorm_sRGB`, Vulkan's `B8G8R8A8_SRGB`), so that blending happens in linear light: shaders write linear colour, the clear colour is linear, and captured bytes are sRGB-encoded. `t.fill_region(g, x, y, w, h, bytes)` writes a rectangle of a texture (a glyph into an atlas) and traps on a rectangle outside it or a byte count that is not `w * h` texels.
- The render state a draw takes: a shader handle's `draw(V, F, instances, vertices, topology, blend, depth, cull)` takes `blend = gpu.Blend.{Opaque, Alpha, Additive, Premultiplied}` (the default `Opaque`; a blend's alpha channel blends as its colours do, so a target texture's alpha is the coverage accumulated, not the last fragment's) and `cull = gpu.Cull.{None, Back, Front}` (a front face winds counter-clockwise in clip space, as on every engine). `draw_indexed(V, F, indices = &buf, count, first, base, …)` draws through a `gpu.Buffer<u32>` made with `gpu.Usage.Index`; the vertex stage's `v` is then the index buffer's value plus `base`.
- Render targets, depth, and MSAA: `gpu.viewport(g, x, y, w, h)` and `gpu.scissor(g, x, y, w, h)` set the viewport and hardware scissor (pixels from the target's top left, y down; `viewport_reset` and `scissor_reset` restore the full target). `gpu.load(g, gpu.Load.Keep)` keeps the target's contents across passes instead of clearing. `gpu.target(g, &t)` redirects draws to a texture (`target_window` restores the window); `gpu.target_add(g, &t)` appends up to 4 colour attachments for multiple render targets (MRT, matching a fragment stage returning a `struct ... gpu` G-buffer). `gpu.target_depth(g, &depth)` attaches a readable `Format.Depth32F` depth texture alongside colour targets, `gpu.target_depth_only(g, &depth)` renders depth only (shadow maps, depth prepasses), and `gpu.target_depth_reset(g)` restores the internal depth buffer. `gpu.msaa(g, samples)` enables 2x or 4x multisample anti-aliasing with automatic resolve (`1` disables).
- Texture formats, mipmaps, and samplers: `gpu.Format` covers `F32x4`, `U8x4`, `F32`, `U32`, `R8` (one-byte `texture<u8>`), `F16x4` (RGBA16F HDR), `F16` (R16F), and `Depth32F` (readable 32-bit float depth). `gpu.texture_mipmapped(g, w, h, format)` allocates a full mipmap chain, `gpu.generate_mipmaps(&t, g)` builds all levels from level 0 on the GPU, and `gpu.sampler(g, gpu.Filter.{Nearest, Linear, Trilinear}, gpu.Wrap.{Clamp, Repeat, Mirror})` creates samplers (with `Filter.Trilinear` interpolating across mip levels).

### `std.win`

`std.win` (Tier 3, macOS) opens native windows with no library outside the system's: AppKit, reached through the Objective-C runtime (`gpu.objc`), with the view, window delegate, and application subclasses made at run time and their methods written as `#[c_callback]` functions.

- `win.open(title, width, height) -> Result<Window, Error>` makes an affine `Window` (titled, closable, miniaturizable, resizable) whose content is a `CAMetalLayer`. The first window also makes the application: a regular app with a menu bar whose app menu has Quit (Cmd-Q). `w.close()` releases it all; `WINDOWS_MAX` (8) windows may be open at once.
- `Window` implements `gpu.Surface` (`metal_layer`, `pixels` in pixels as points times the backing scale; `vk_*` give 0), so `await gpu.open(&w)` draws into it.
- Events come out of a bounded per-window queue (`QUEUE_MAX`, 256, with moves, deltas, resizes, and scrolls merged and overflow counted by `win.dropped`) as a tagged `Event`: `Close`, `Quit`, `Resize { width, height, scale }`, `Focus(bool)`, `KeyDown { key, mods, repeat }`, `KeyUp { key, mods }`, `Text([u8; ..32])`, `Preedit { text: [u8; ..32], cursor: u8 }`, `MouseMove { x, y }`, `MouseDelta { dx, dy }`, `MouseDown`/`MouseUp { button, x, y, clicks, mods }`, `Scroll { dx, dy, precise }`, `ScaleChanged(f32)`, `Menu(u32)`, and `DropFile(u16)`. Positions and sizes are pixels from the content's top left.
- `Key` names a key by its place on the keyboard (a US layout's names) and comes from macOS virtual key codes (`win.mac_key`); the characters the user's layout makes, dead keys composed, arrive separately as `Text` through `interpretKeyEvents:` and the `NSTextInputClient` methods the view implements.
- An input method's marked text comes as `Preedit`: `setMarkedText:selectedRange:replacementRange:` pushes the text (at most `TEXT_MAX` bytes, cut at a character's boundary, by `win.push_preedit`) and where the caret is in it, and `unmarkText` and a commit (`insertText:`) push a `Preedit` of no text before the `Text`. `win.set_ime_rect(w, x, y, width, height)` says where the caret is, in pixels from the content's top left: `firstRectForCharacterRange:actualRange:` answers with that rectangle in screen coordinates (and fills `actualRange`), which is where the input method's candidate window goes.
- The clipboard, pointer, window modes, VSync, and gamepads: `win.clipboard_set(text)` and `win.clipboard_get(out) -> usize` read and write the general pasteboard's UTF-8 text (`NSPasteboard`, `public.utf8-plain-text`; what `clipboard_get` copies is cut at a character's boundary); `win.set_cursor(w, Cursor)` sets the pointer's shape (`NSCursor`), `win.set_cursor_visible(w, bool)` shows/hides it, and `win.set_cursor_locked(w, bool)` locks and disassociates the pointer for raw relative `Event.MouseDelta` movement; `win.set_fullscreen` / `win.set_borderless_fullscreen`, `win.set_min_size` / `win.set_max_size`, `win.set_size`, `win.set_icon`, and `win.set_vsync` (`CAMetalLayer.displaySyncEnabled`) control window presentation; `win.gamepad_count()` and `win.gamepad_state(index)` poll connected controllers via macOS `GCController`.
- Native desktop integration: `win.menu_add(menu_title, item_title, key, mods, id)` and `win.menu_add_separator(menu_title)` populate the native menu bar with shortcuts that deliver `Event.Menu(id)`; `win.open_file_dialog`, `win.open_dir_dialog`, `win.save_file_dialog` (`NSOpenPanel`/`NSSavePanel`), and `win.confirm` (`NSAlert`) show native modal dialogs; `win.is_dark_mode()` queries the system appearance; dropping files onto a window queues `Event.DropFile(handle)`, whose UTF-8 path (up to `DROP_PATH_MAX`, 1024 bytes) is read with `win.drop_path(w, handle, out)`.
- `w.poll()` takes a queued event without waiting; `await w.next()` parks the task until one comes and costs nothing while idle. With an executor, the executor's idle wait becomes AppKit's run loop (`os.runloop`, chosen at build time by `hal.host.app_loop()`): `nextEventMatchingMask:untilDate:inMode:dequeue:` plus `sendEvent:` (never `[NSApp run]`), with the kqueue a `CFFileDescriptor` source of that loop so that timers, sockets, and the GPU's fence thread end the wait too. `win.wake()` ends a wait from any thread.
- A resize keeps the layer's `drawableSize` and `contentsScale` in step (a move to a display of another scale included). During a live resize the view runs the executor's tasks from `setFrameSize:` so the frame is drawn inside the drag, and the layer presents with its Core Animation transaction (`presentsWithTransaction`, which `gpu.metal` honours), so content never stretches.
- Other hosts get the same API with `open` returning `Error.Unsupported` (`app.host.gyr`); parts get the shared queue, text, preedit and key code code that `std/win/tests` checks under `gyr test std`. `test/hw/gpu/window` is the example, with a `smoke` mode that checks a captured frame's pixel, the events the window system's own posted events make (a dead key's `Preedit` among them), the clipboard (set, read back, the user's own text put back), the pointer's shapes and the rectangle an input method's candidate window goes to.

## Packages outside std (`lib/`)

`std` stays toolkit-free: what a GUI program needs above `std.gpu` and `std.win` lives in path packages under `lib/`, which a project names in `[deps]` (`gfx = { lib = "gfx" }`, or from inside the source tree `gfx = { path = "../lib/gfx" }`, docs/toolchain.md). `meson install` puts them in `share/gyr/lib` beside `share/gyr/std`.

### `lib/gfx`

`lib/gfx` (Tier 3) is a 2D engine for GUIs and 2D games and the text layer under them, in Gyr with no external library (no CoreText, FreeType or HarfBuzz):

- `gfx.font` parses TrueType and OpenType fonts from their bytes: `glyf` and CFF outlines (Type 2 charstrings with subroutines, hints skipped, FDSelect for CID-keyed fonts), `cmap` formats 0, 4, 6, 12 and 13, `hmtx`/`hhea`, `head`, `maxp`, `OS/2` metrics, `kern` format 0, and `.ttc` collections, so `/System/Library/Fonts` is read directly. The glyphs of the 128 ASCII code points are looked up once, when the font is parsed, so measuring and drawing ASCII text takes no `cmap` search for each character. Every read is bounds-checked: a malformed font gives an `Error`, never a trap. Fixed caps (`OUTLINE_POINTS_MAX`, `COMPOSITE_DEPTH_MAX`, `CFF_STACK_MAX`, `CFF_CALL_DEPTH_MAX`, …) give `Error.Limit` naming the cap. CFF2 and `seac` accented glyphs are refused as `Unsupported`.
- `gfx.raster` turns an outline into 8-bit coverage by signed-area accumulation (as font-rs and stb_truetype do), curves flattened to about 0.05 px, at one of `SUBPIXELS` (4) x offsets; `RASTER_DIM_MAX` (256) bounds a glyph. `raster.dump` prints coverage as ASCII art or hex (`test/gfx/dump`).
- `gfx.atlas` places glyphs on shelves in a texture and caches them by (face, glyph, size, subpixel offset): `CACHE_MAX` (4096) glyphs, `SHELVES_MAX` (512) shelves, `ATLAS_DIM_MAX` (4096) texels, least recently used eviction that spares what the last two frames drew.
- `gfx.mono` lays out monospace lines: cells of the primary font's advance, two for East Asian Wide code points, tab stops, a fallback font when the primary's `cmap` lacks a code point, and whole-pixel line height and baseline.
- `gfx.layout` lays out proportional text beside it: `measure_text(font, size, utf8)` is the width of a run (each glyph's advance and the font's kerning, what `gfx.text` draws), and `wrap(font, size, utf8, max, &mut lines)` breaks a paragraph into `Line`s (`start`, `end`, `width`) at spaces, tabs and line breaks, leaving a word wider than `max` whole; it measures a line a word at a time from where the pen stood after the words before it (as `measure_text` would measure the whole line, to the bit), so a paragraph costs time in proportion to its length. Each has a fallback twin, `measure_text_fb(a, b, size, utf8)` and `wrap_fb(a, b, size, utf8, max, &mut lines)`, that takes a second font: a code point the first font's `cmap` lacks is measured with the second's glyph (and the second's kerning, between two of its own glyphs), as `gfx.text_fb` draws it and as `gfx.mono` does for its cells. `face_glyph(a, b, cp)` says which face (0 the first, 1 the fallback) and which glyph a code point comes from.
- `gfx.xform` is the 2D affine `Transform` a camera is made of (`identity`, `translate`, `scale`, `rotate`, `rotate_about`, `then`, `apply`, `invert`, `stretch`) with the `sin` and `cos` it turns by (polynomials in f32 arithmetic, the same bits on every machine).
- `gfx` is the renderer: `new(&mut dev)`, then per frame `begin`, the shapes `rect`, `round_rect`, `border`, `turned_rect`, `shadow`, `circle`, `ring`, `ellipse`, `ellipse_lines`, `triangle`, `triangle_lines`, `regular_poly`, `regular_poly_lines`, `poly` (ear-clipped simple polygons), `poly_lines`, `line` (a capsule), `gradient`, the sprites `sprite`, `sprite_part` and `sprite_turned`, the text `text(font, size, x, y, utf8, color)` and its fallback twin `text_fb(a, b, size, x, y, utf8, color)` (a code point `a`'s `cmap` lacks is drawn with `b`'s glyph, so a CJK or symbol face beside the text face shows what the first has not), `glyph`, `paragraph` and `paragraph_fb` (wrapped text, with and without a fallback) and `mono_line` (a `gfx.mono` line), blend mode switching (`gfx.blend(Blend.{Opaque, Alpha, Additive, Premultiplied})`), and `end`, which draws every quad (`QUADS_MAX`, 65536) in painter's order as instanced quads. Every shape is shaded by its signed distance in the fragment stage, so its edges are antialiased at any camera; glyph quads sample the atlas texel for texel; a sprite samples its `gpu.Format.U8x4` texture through a sub-rectangle, half a texel inside its edges, tinted and turned about a pivot. Colours and sprite texels are given as sRGB and blended in linear light (`gpu.srgb`).
- The frame's state is a clip stack and a camera: `push_clip(x, y, w, h)` cuts to the intersection with the clip in force (`CLIPS_MAX`, 64) and `pop_clip` takes it off; `camera(&transform)` makes the quads' coordinates the camera's units (`to_world` and `to_screen` convert a point either way). A batch is drawn when the frame ends, when the sprite texture changes (`texture(&tex)`) or when the camera does, so a frame is one draw call, or one per texture or camera.
- Beside the window: `target_size(w, h)` says how large the target is when it is not the window's own size (a texture's, or a window that has just been resized, which the swapchain takes only at its next present), `new_offscreen(&mut dev)` makes a renderer for a device with no window (its texels are linear light, as the fragment stage's colours are), `sprite_linear` and `sprite_linear_turned` draw a texture whose texels are linear already (what a target texture holds, which an sRGB sprite would darken twice), and `device(&mut r)` is the device itself, for what a frame does beside the renderer (presenting, a target, a shader block of the program's own).

- `gfx.sysfont` finds the system's faces: `mono(&mut buf)` (Menlo or SF Mono on macOS, DejaVu Sans Mono, Liberation Mono or Noto Sans Mono on Linux, Consolas on Windows), `text(&mut buf)` for a GUI's labels (SF, Helvetica, DejaVu Sans, Segoe UI ...) and `fallback(&mut buf)` for the CJK and symbols they lack (Hiragino, Arial Unicode, Noto Sans CJK, Microsoft YaHei), each the first path that reads and parses, else `gfx.testfont`'s face; `is_builtin(&buf)` says whether the test face stood in. The face borrows the buffer, which the caller keeps.
- `gfx.open_window(title, w, h)` (async) opens a window and its device together, closing the window again when the device cannot be made, as `Result<(Window, gpu.Gpu), gfx.Error>` (`Error.Window` carries `win.Error`); `close_window(dev, w)` and `close_all(r, dev, w)` take them down in order. A renderer holds a reference to its device, so the three stay separate values.

`gyr test lib/gfx/tests` runs its tests natively (the font reader and its fuzzing of truncated and corrupted fonts, the rasteriser, the atlas, monospace and proportional layout, the transforms, and, on a Mac, system fonts). `test/gfx/run.sh` holds the coverage dump and a captured frame (msl and spirv) to their references. `lib/gfx/examples/view` shows a source file in a `std.win` window with line numbers. Its glyph atlas is a `gpu.Format.R8` texture.

### `lib/canvas`

`lib/canvas` (Tier 3) is the thin layer that makes a frame of a window, a device and a clock, so that a shader in a window is a shader and a loop:

- `canvas.input` is a frame's mouse, keys, events and clock with no window and no GPU: `input.new(w, h, scale)`, then per frame `begin` (the frame's deltas start again), `feed(event)` and `tick(now_ns)`; `held`, `hit`, `released`, `text`, `button`, `next_event` read it. A frame's deltas (the mouse's movement, the wheel, the keys that went down or up, the text) last one frame.
- `canvas` is a `Core` (the device, two samplers, the frame's input, clock and `FrameUniforms`) plus a window: `await canvas.open(title, w, h)`, then per frame `canvas.frame(&mut c)` (takes the window's events, ticks the clock, fills the uniforms; false when the window asked to close), `await canvas.present(&mut c)`, and `canvas.close(c)`. `canvas.gpu(&mut c.base)` is the device itself, for a program's own buffers, textures, dispatches, targets, viewport and scissor; `canvas.uniforms(&c.base)` is what a shader binds as its frame (`size`, `motion`, `mouse`, `time`, `dt`, `frame`, `scale`, `buttons`), and `canvas.fill(&c.base, &mut u, w, h)` the same for a target of another size.
- `canvas.screen` is the built-in fullscreen triangle (`FULLSCREEN_VERTICES` = 3 vertices, `v` = 0, 1, 2 the corners `(-1, -1)`, `(3, -1)`, `(-1, 3)`), loaded once with `canvas.screen.load(canvas.gpu(&mut c.base))` and drawn by `canvas.blit` (texel for texel) or `canvas.blit_linear`: what puts a compute stage's or an offscreen pass's texture in the window. A fragment shader's own vertex stage is those six lines.
- `canvas.offscreen` is the same frame with no window: `headless(w, h)` makes a target texture, `frame`, `present` and `close` as in a window, and `target(&o)` is the texture a test reads back.

`gyr test lib/canvas/tests` runs its tests natively (a frame's clock, mouse, keys, text and events). `test/canvas/run.sh` type-checks its three examples (`plasma`, a Shadertoy-style fragment shader; `compute`, a compute stage blitted by the fullscreen triangle; `feedback`, two targets that swap) and holds a headless canvas's frame, uniforms and blit to a golden on msl and spirv.

### `lib/game`

`lib/game` (Tier 3) is a Raylib-style game layer on `std.win`, `std.gpu` and `lib/gfx`. Raylib's polling loop needs no closures, callbacks or vtables, which Gyr does not have: a program asks for its events and draws.

```gyr
var (w, dev) = await gfx.open_window("demo", 800, 600)?
var r = gfx.new(&mut dev)?              // the renderer: game draws through it
var g = game.new(r, &mut w)              // the window is the game's to poll
while game.begin(&mut g) {               // false when the window asked to close
    game.clear_background(&mut g, game.rgb(0x1E2127))
    if game.is_key_pressed(&g, Key.Space) { fire() }
    game.draw_circle(&mut g, game.mouse_pos(&g).0, 12.0, game.rgb(0xE06C75))
    await game.end(&mut g)               // draws the frame and presents it
}
game.close(g)
gfx.close_window(dev, w)
```

A game owns its renderer and borrows what the renderer borrows: the device stays the program's (a renderer holds a reference to it, and a struct cannot hold both), and so does the window, which a game with no window does not have. `new` therefore takes a renderer and cannot fail; `headless(renderer, &texture)` is the same game with a texture in place of the window (`gfx.new_offscreen`'s renderer, `gpu.read_texture` to read the frames back).

- `game.input` is a frame's keys, mouse and text with no window and no GPU, as Raylib's input functions ask for them: what is down now against what was down in the frame before, so `is_key_down`, `is_key_pressed` and `is_key_released` (and the three for a mouse button) need no per-event bookkeeping, and a key that went down and up inside one frame is neither. `mouse_pos`, `mouse_delta` and `mouse_wheel` last one frame, `text` is what was committed, and a `Focus(false)` event releases what was held (no key up comes for it). `key_bit` is the same table as `canvas.input`'s.
- `game.clock` is a frame's time: `tick(now_ns)`, `dt`, `time`, `frame`, frames per second over the last half second, and an optional fixed timestep (`set_fixed(dt)`, `steps()` for the whole steps a frame makes, at most `STEPS_MAX` = 8, and `alpha()` to blend the last two states).
- `game` is the frame around the renderer: `begin` takes the window's events (never waiting), polls gamepads, ticks the clock and starts the renderer's frame, returning false when the window asked to close (Raylib's `!WindowShouldClose()` and `BeginDrawing()` in one); `await end` draws the quads and presents. Raylib's names for the draws: `clear_background`, `draw_rect`, `draw_rect_lines`, `draw_circle`, `draw_circle_lines`, `draw_ellipse`, `draw_ellipse_lines`, `draw_triangle`, `draw_triangle_lines`, `draw_poly`, `draw_poly_lines`, `draw_polygon`, `draw_polygon_lines`, `draw_line`, `draw_texture`, `draw_texture_pro`, `draw_sprite_frame`, `draw_anim`, `draw_tilemap`, `draw_text` and `measure_text`; `load_texture` and `load_texture_bytes` load QOI/PNG images through `lib/img`; `begin_blend_mode` / `end_blend_mode` switch blend modes; `set_font` gives the text a `gfx.font` font; `game.sprite` provides `Sheet`, `Anim`, and `Tilemap`. `begin_mode_2d(&camera.Camera2D)` / `end_mode_2d` make the coordinates a camera's (`to_screen`, `to_world`), `begin_texture_mode(&tex)` / `end_texture_mode` draw into a texture instead of the window (`draw_texture_linear` and `draw_texture_pro_linear` draw such a texture back: its texels are linear light, which an sRGB sprite would darken twice), and `renderer` and `device` are the rest of `lib/gfx` and `std.gpu` one call away (the device flushes the quads drawn so far, so a shader block of the program's own draws after them).

`gyr test lib/game/tests` runs its tests natively (the input sets, raw mouse delta and gamepads, the clock and fixed timestep, the 2D camera's transform, sprite sheets, animations and tilemaps). `test/game/run.sh` type-checks both examples (`lib/game/examples/bounce`, a top-down game with a camera, minimap render texture and HUD; `lib/game/examples/arena`, a twin-stick/mouse-aimed neon arena shooter combining `std.math`, `lib/img`, `lib/audio`, `std.win` gamepads/fullscreen/VSync and `lib/gfx` blend modes and SDF shapes), builds and links `arena` on macOS, and holds a headless game's frame, camera, render texture, blend modes, ellipses/triangles/polygons, PNG texture loading, tilemap and input to a golden on msl and spirv.

### `lib/img`

`lib/img` (Tier 3) decodes QOI and PNG images into packed RGBA8 bytes in pure Gyr with zero external libraries:

- `img.qoi` decodes and encodes Quite OK Image (QOI) files (3- and 4-channel, all opcodes, end-marker check).
- `img.deflate` implements RFC 1950 (zlib + Adler-32) and RFC 1951 (DEFLATE stored, fixed Huffman, dynamic Huffman, LZ77).
- `img.png` decodes PNG files (color types 0/2/3/4/6, bit depths 1/2/4/8/16, `PLTE`, `tRNS`, all 5 scanline filters, non-interlaced and Adam7 interlaced, CRC-32 validation via `std.math.crc32`).
- `img.decode(bytes, &mut out)` and `img.load(path, &mut out)` auto-detect QOI vs PNG and append RGBA8 pixels into `out`.

### `lib/audio`

`lib/audio` (Tier 3) provides zero-external-dep game audio over macOS CoreAudio (`AudioToolbox` `AudioQueue`):

- `audio.wav` decodes RIFF/WAVE files (PCM 8/16/24/32-bit and IEEE float 32-bit, mono or stereo) into interleaved `f32` samples and encodes 16-bit PCM WAVs.
- `audio.mixer` is a pure Gyr 32-voice resampling software mixer with linear interpolation, volume, pitch shifting, stereo panning, looping, pause/resume, and a dedicated music channel.
- `audio` wraps macOS CoreAudio output (`audio.open`, `audio.load_wav`, `audio.load_wav_bytes`, `audio.load_pcm`, `audio.unload`, `audio.play_sound`, `audio.play_sound_ex`, `audio.play_music`, `audio.set_volume`, `audio.set_pitch`, `audio.set_pan`, `audio.set_looping`, `audio.set_master_volume`, `audio.close`) and links `AudioToolbox` automatically on macOS via `[c.macos] shared`. Sample memory is managed by a coalescing free-list pool (reclaimed on `unload`), and `load_pcm` copies sample data outside the CoreAudio spinlock before publishing the clip.

### `lib/gui`

`lib/gui` (Tier 3) is a GUI layer on `std.win`, `std.gpu` and `lib/gfx`. Gyr has no heap allocator and no dyn trait objects, so there is no OOP widget tree: a frame's widgets are a flat, bounded array of boxes and what each widget keeps between frames is an entry of a small fixed table keyed by its id. A frame takes two passes.

```gyr
var ui = gui.new()
loop {
    gui.frame(&mut ui, &font, w, h, scale)      // pass 1 begins
    let side = gui.col(&mut ui, gap)            // containers: open ... end
    let add = gui.button(&mut ui, "add")        // a widget: its id
    let name = gui.text_input(&mut ui, "name")
    gui.end_of(&mut ui, side)                   // (or gui.end: the innermost)
    gui.arrange(&mut ui)                        // pass 1 ends: the rectangles
    draw.frame(&mut ui, &mut r)                 // pass 2: the input, then the frame
    if gui.clicked(&ui, add) { ... }            // what a widget answered
    await dev.present()
}
```

A window's program writes the frame's start and end as one call each (`gui.draw.begin` and `gui.draw.end`, below).

- `gui.layout` is the boxes of a frame and pass 1. `Size` is how a box is sized on an axis (`Fit` to its content, `Fixed` pixels, `Grow` into a share of what its parent has left, by weight), `Style` is what a box is declared with (direction, sizes, padding, gap, cross-axis alignment, and how it is drawn), `Box` is a node of the flat array (`NODES_MAX`, 2048, with the frame's own root box), and `Tree` holds them with the labels they carry (`TEXT_MAX`, 32768 bytes), the containers that are open (`DEPTH_MAX`, 48), and deferred overlay roots (`OVERLAYS_MAX`, 64). `measure` works out each box's content size children first, `arrange` hands out the rectangles parents first; a `Fit` child never grows past its container's content box. What does not fit is counted as dropped, never a trap. A style is written as a chain from `layout.row(gap)`, `layout.col(gap)` or `layout.style()`, each step changing one thing: `grow()` (both axes), `grow_w()`, `grow_h()`, `fixed_w(px)`, `fixed_h(px)`, `padded(p)`, `padded_xy(x, y)`, `spaced(gap)`, `centered()`, `filled(color)`, `rounded(r)`, `bordered(color, w)` and `clipped()` (`gui.open(&mut ui, &layout.col(gap).grow().padded(pad))`). The common containers come ready made: `gui.fill_col(ui, gap)` and `gui.fill_row(ui, gap)` fill what their parent has left, `gui.pane(ui)` does that as a column with the theme's padding and gap, and `gui.flex(ui)` is empty space that takes what its container has left along its direction, putting what follows at the far end.
- `gui.state` is the retained state: an `Entry` (hover, pressed, clicked, changed, focused, boolean/open flags, selected index, slider/drag/scroll/split/HSV values, a text widget's text up to `state.TEXT_MAX` = 1024 bytes, caret, and selection, what those flags have eased to for drawing — `hover_a`, `press_a`, `on_a`, `open_a` — a value of the program's own (`tween`), and a scroll area's speed and wheel run for its inertia) in a fixed table of `STATE_MAX` (512) entries keyed by widget id (found through an open-addressed index of `state.INDEX_SLOTS` (2048) slots that `state.slot` keeps in step, so `state.find` and `state.get` look at a slot or two, also for a box that has no entry), plus an `UNDO_MAX` (8) undo/redo stack for the focused text widget. An id comes from the container a widget is in, what kind of widget it is and what it is called (`state.id_of` over the parent's seed, the `Kind` and the label: `layout.key_of`); the place among its siblings counts only to tell apart like widgets of one kind and one label in one container (the second "OK" button), so a label put in front of a text field, or a section folded open above a slider, leaves their state where it was. `gui.push_id` / `gui.pop_id` give a list of like widgets ids of their own, and `layout.next_id(tree, kind, label)` says what id the next widget declared would get. A full table takes the least recently seen entry's place, counted as dropped. Every count of what was dropped is the frame's: `gui.dropped` is what the last frame did not fit, and `gui.report(ui, &mut out)` appends a line for each problem of the frame, naming the cap it ran into (`layout.NODES_MAX`, `layout.TEXT_MAX`, `layout.DEPTH_MAX`, `layout.OVERLAYS_MAX`, `state.STATE_MAX`, `input.OPS_MAX`, `input.TEXT_MAX`), with containers opened and not closed (each named, innermost first, by its kind and label, or the first labelled widget it holds, and the containers it is in: `Box holding Label "Fill Mode", in Scroll in Panel "Inspector"`), `gui.end` called with nothing open, and `gui.end_of` calls that did not name the innermost container. `gui.end_of(ui, id)` closes the container whose id its open (`open`, `row`, `col`, `panel`, `scroll`, `split`, `pane`, `table_begin`, `table_body`, `table_row` ...) returned: when a container opened inside it was left open, that one is closed with it and the report names both, so an unbalanced frame says where it went wrong and the containers after it stay where they belong; an id that names no open container closes nothing. In a debug build (`std.build.DEBUG`), `gui.arrange` writes the report to stderr whenever it differs from the frame before's, and a query that reads a flag pass 2 sets (`clicked`, `hovered`, `active`, `changed`, `any_changed`, `table_sort_changed`) asked before pass 2 answered the frame says so on stderr, once for each widget and query, naming the widget: `gui.frame` cleared what it reads, so it answers false until `gui.interact`, `gui.draw.frame` or `gui.interact_end` has run. An `open` dropped past `DEPTH_MAX` or `NODES_MAX` is owed its `end`, which closes nothing (its id is 0, which `end_of` takes the same way), so that the containers around it stay as they were.
- `gui.input` is a frame's mouse, keys, committed text and preedit, fed from `std.win`'s events (`feed`) or from `lib/game`'s per-frame input (`feed_game`); the keys and the text are kept in the order they came, so a Backspace between two typed characters lands between them. `gui.theme` holds the colours (as written, made linear when drawn) and scaled metrics: `theme.dark(scale)` and `theme.light(scale)` (`gui.new()`, `gui.new_light()`, `gui.with_theme(t)`, and runtime switching with `gui.set_theme(&mut ui, gui.THEME_DARK | gui.THEME_LIGHT)`).
- The frame's faces: `gui.frame(ui, font, w, h, scale)` takes one font, `gui.frame_fonts(ui, &gui.Fonts { text, text_fallback, mono, mono_fallback }, w, h, scale)` takes the text face with a fallback face beside it (a code point the first face's `cmap` lacks is measured and drawn with the second's glyph, as `gfx.text_fb` does, so CJK and symbols render cleanly) and the monospace face (and its fallback) that an editor's cells are laid out with.
- `gui.widgets` provides a desktop widget suite:
  - Controls: `label`, `label_wrapped`, `button`, `checkbox`, `toggle`, `slider`, `drag_float`, `progress`, `text_input` (horizontal scroll, word jump, undo/redo, IME preedit, Cmd-A/C/X/V clipboard), `text_area` (multiline editing and scroll), `tabs`, `radio`, `segmented`, `dropdown`, `tree_node`, `color_picker` (HSV), `viewport`, `image`, `spacer`, and `separator`.
  - `editor` (`gui.editor`), the document editor an editor or an IDE is built around: see below.
  - Containers and virtualization: `open`, `row`, `col`, `fill_row`, `fill_col`, `pane`, `panel` (titled container), `scroll` (clipped, wheel- and scrollbar-draggable, coasting after a wheel gesture), `split` (draggable divider), and `virtual_begin`/`virtual_end` for virtualized lists of thousands of rows within `NODES_MAX`; each closed by `end` or `end_of`. `spacer` and `flex` are empty space, a fixed amount and what is left.
  - Tables (`gui.table`, see below): `table_begin`, `table_header`, `table_header_end`, `table_body`, `table_row`, `table_cell`, `table_cell_text`.
  - Drag and drop (see below): `drag_item`, `drop_zone`, `make_draggable`, `make_drop_target`.
  - Deferred overlays (drawn after the main tree, hit-tested before it, unclipped by parent panels): `popup_begin`/`popup_end`, `context_menu_begin`, `modal_begin`/`modal_end`, `tooltip`, plus `open_popup`, `close_popup`, and `is_open`.
  - Queries and per-widget overrides: `clicked`, `hovered`, `active`, `focused`, `changed`, `checked`, `value`, `selected`, `color`, `scroll_offset`, `text` (and their `set_*` setters), `wants_mouse` / `wants_keyboard`, `rect` / `clip_rect`, `with_bg`, `with_fg`, `with_border`, `with_radius`, `with_size`, `with_font_size`, `with_disabled`, and frame-level `focus`, `set_focus`, `cursor`, `ime_rect`, `any_changed`, `dropped`, and `boxes`.
- Widgets bound to the program's values (`gui.checkbox_bind(ui, "dark", &mut app.dark)`, `toggle_bind`, `slider_bind`, `drag_float_bind`, `radio_bind`, `tabs_bind`, `segmented_bind`, `dropdown_bind`, `color_picker_bind`, `text_input_bind` and `text_area_bind` into a `[u8; ..N]`): each shows the value it is given and writes back what the user changed, returning whether it did, so the program keeps one copy of its state and needs no `set_*` before the frame and no read-back after it. A change made in pass 2 reaches the variable at the widget's next declaration (the frame after, which `gui.any_changed` owes at once); until then a change of the program's own does not overwrite it, and otherwise what the program holds is what the widget shows, a menu command's or an undo's change included. A colour picker keeps its hue for a grey; `gui.last(ui)` is the id of the widget just declared, for `tooltip` and the other queries.
- `gui.labelf(ui, "clicks {}", n)` is a label of formatted text (`std.fmt`'s format strings, checked at compile time), at most `LABELF_MAX` (256) bytes cut at a character's boundary.
- `gui.interact` is the first half of pass 2, with no GPU: hit-testing overlays before the main tree against the frame's input, hover, press and click, Tab/Shift-Tab focus traversal, Escape dismissal, scrollbar and divider dragging, drag-float scrubbing, a table's sort and column resize, a drag and its drop, text editing, undo/redo, and clipboard handling (`interact_with` accepts custom clipboard callbacks for headless tests; `gui.interact` passes `std.win`'s). It also eases what the widgets are drawn with and coasts the scroll areas (`gui.anim`), and tracks `wants_mouse` / `wants_keyboard`, the pointer shape (`gui.cursor` for `win.set_cursor`), and the IME candidate rectangle (`gui.ime_rect` for `win.set_ime_rect`). `interact_begin` and `interact_end` are its two halves, for a frame that has an editor (which takes its own input step between them).
- `gui.draw` is the second half: the frame's boxes as `lib/gfx` calls under the clip stack. `gui.draw.render(ui, r)` paints the main tree then deferred overlays (`gui.draw.frame(ui, r)` interacts then paints); `render_main` and `render_overlays` split the two layers so callers can draw an embedded GPU viewport or `gui.draw.image` / `image_tinted` underneath popups, dropdowns, tooltips, and modals. It is the only module of `lib/gui` that needs `lib/gfx`'s renderer, so everything else runs with no GPU under `gyr test`.
- A window's frame from start to end is two calls of `gui.draw`: `draw.begin(ui, r, &host, &font)` (or `begin_fonts` with `gui.Fonts`) begins the renderer's frame, clears the target to the theme's background and begins the GUI's at the Host's size and scale, and `await draw.end(ui, r)` arranges, interacts, draws, ends the renderer's frame and presents it, after which the widgets' answers are read. `draw.end_editor(ui, r, id, &mut text, &mut st)` is the same for a frame with an editor (pass 2 in its three steps and the editor's text between the main tree and the overlays), and `draw.finish` / `draw.finish_editor` are the two without presenting, for a program that presents its windows itself. `draw.clear(ui, r)` is the clear alone. A frame that draws a layer of its own between the main tree and the overlays, and a panel inside `lib/game`'s loop (whose `game.begin` and `game.end` begin, end and present the renderer's frame), take the steps themselves.
- The inspector is a debug overlay over the frame: every box outlined in a colour by its depth, the box under the mouse filled with its content box outlined inside its padding, and beside the mouse what `gui.inspect_text(ui, &mut out)` says: how full the frame's tables are (boxes, state entries, label bytes and overlays against their caps), the caps the frame ran into and how unbalanced it is, then the box's kind and label and the containers it is in, its id, its rectangle and content size, how it is sized and padded, and its state entry. `gui.draw.render_overlays` (and so `render`, `frame`, `end`, `finish`) draws it last while it is on (`gui.set_inspect`, `gui.inspecting`); F12 turns it on and off in a debug build, and `gui.set_inspector_key(ui, Some(key))` names another key (`None`: no key) in any build. `gui.inspected(ui)` is the box it shows. `gui.draw.inspector(ui, r)` draws it on demand.
- `gui.test` drives a frame's widgets from a test by their labels: `test.find(ui, "add")` is the id of the box of that label (a button's or a checkbox's text, a text field's placeholder, a panel's title; a box the mouse can be over before one it cannot), `test.find_kind` the same of one kind, and `test.click(ui, "add")`, `double_click`, `hover`, `wheel(ui, label, dy)`, `drag(ui, source, target)`, `type_into(ui, "name", "Ada")`, `type_text`, `key(ui, Key.Tab)` and `key_with(ui, key, test.cmd())` feed the events a person would and run pass 2a with a clipboard of the module's own (`test.clipboard`, `test.clip_set`), so that `assert(gui.checked(&ui, test.click(&mut ui, "dark")))` is a whole test step. A label no box of the frame has does nothing and gives 0 or false.

#### Tables

A table is declared like everything else, in pass 1, and answered after pass 2. What it keeps between frames is an entry of the state table: the column it is sorted by, which way, which row is selected, and one entry a column (the width the program set, and the width this frame's cells are laid out with).

```gyr
let t = gui.table_begin(&mut ui, &style)        // the table and the row its headers go in
gui.table_header(&mut ui, t, 0, "Name")         // click: sort by it (again: the other way)
gui.table_header(&mut ui, t, 1, "Age")          // drag the grip on its right edge: resize
gui.table_header_end(&mut ui)
let body = gui.table_body(&mut ui, t)           // the scrolling body
let (first, last) = gui.virtual_begin(&mut ui, body, rows, row_h, view_h)
for r in first..last {
    gui.table_row(&mut ui, t, r, row_h)         // a click selects it
    gui.table_cell_text(&mut ui, t, 0, name_of(order[r]))
    gui.table_cell_text(&mut ui, t, 1, age_of(order[r]))
    gui.end(&mut ui)
}
gui.virtual_end(&mut ui, rows, last, row_h)
gui.end(&mut ui)                                 // the body
gui.end(&mut ui)                                 // the table
// ... pass 2 ...
if gui.table_sort_changed(&ui, t) {
    let (col, asc) = gui.table_sort(&ui, t)
    if col == 1 { gui.sort_by_f32(&mut order, &ages, asc) } else { gui.sort_by_bytes(&mut order, &names, 10, asc) }
}
```

The library sorts nothing of the caller's: it says which column is sorted and which way (`gui.table_sort`, `TABLE_UNSORTED` when none is; `gui.table_sort_changed` for the frame a header was clicked in), and `gui.sort_by_f32` / `gui.sort_by_bytes` reorder an array of row indices the caller keeps (`gui.table_order` fills it with 0, 1, ... n-1) by keys the caller has for the sorted column — a stable merge sort, so rows of one key keep the order they had. A frame's rows are read through that array. `gui.table_selected` / `gui.table_set_selected` are the selected row (`TABLE_NO_ROW` when none is), and `gui.table_col_width` / `gui.table_set_col_width` a column's width (0 fits its title again, never under `table.MIN_COL_W`). A column is as wide as its title needs until it is resized or given a width; a table that is wider than the space it has is cut by its own clip.

#### Drag and drop

A box that carries `layout.DRAG` is a drag source and one that carries `layout.DROP` a drop target: `gui.drag_item(ui, text, payload)` is a chip that can be carried, `gui.drop_zone(ui, style)` a container that takes drops, and `gui.make_draggable(ui, id, payload)` / `gui.make_drop_target(ui, id)` mark a box that is already declared (the box under the mouse is the one that is taken, so a card is dragged by the part of it that carries `DRAG`).

A press on a source becomes a drag once the mouse has travelled `anim.DRAG_REACH` (5 points) with the button down; from then on `gui.dragging` is true and `gui.drag_payload` says what is carried, the source is drawn faded and a ghost of it follows the cursor, every drop target is outlined and the one under the mouse (`gui.drop_hovered(ui, id)`) washed in the accent. The button coming up over a target is the drop: `gui.drop_accepted` is true for that one frame, with `gui.drop_payload`, `gui.drop_target` and `gui.drop_source`; over nothing, or after Escape or `gui.cancel_drag`, nothing is dropped. A press that does not travel is still a click, and a press that became a drag is not one. The topmost target under the mouse wins, overlays before the main tree, and an open modal blocks what is under it.

#### Time, animation and scroll inertia

`gui.frame` and `gui.frame_fonts` take the frame's time from the monotonic clock: `gui.dt` is the time since the previous frame (at most a tenth of a second, so a program that was idle does not jump), and `gui.time` the time since the first. `gui.frame_dt` and `gui.frame_fonts_dt` take it instead — what a game with a clock of its own, and a test, uses; a frame of no time lands everything at once.

`gui.anim` is the easing: `step` closes the gap to a target by 1 - e^(-rate*dt) a frame, the same at any frame rate, and `decay` takes a velocity's speed away. Pass 2 uses them for what a frame draws: a control's fill travels between its colours as the hover and a held press ease (`HOVER_RATE`, `PRESS_RATE`), a checkbox's tick fades and a toggle's knob slides as being on eases (`ON_RATE`), a popup, a dropdown's list and a modal fade in as their open state eases (`OPEN_RATE`), a split's divider and a scroll bar do the same. `gui.tween(ui, id, target, rate)` eases a value of the program's own, kept under an id of its choosing.

A scroll area the wheel has fed for `anim.COAST_MIN` (3) frames in a row keeps moving when the wheel stops, losing `anim.FRICTION` of its speed a second until it is under `anim.STILL` pixels a second or reaches an end; one notch of a mouse wheel ends where it lands, and holding the scroll bar stops a coast. `gui.animating` says whether anything was still easing or coasting when the last frame ended: a program that draws only when something changed keeps drawing while it is true (as `lib/gui/examples/widgets` and `studio` do, with `os.runloop.wait_event(4000, false)` for the frames in between).

#### A document editor

Where a `text_area` keeps its own 1024 bytes in the state table, `gui.editor` edits text the caller owns, of any size, and lays it out in monospace cells with `gfx.mono` (the frame's `mono` face and its fallback; a wide code point takes two cells, a tab reaches the next stop), with a gutter of line numbers, the caret's line, the selection, scroll bars and an input method's marked text.

```gyr
var text: [u8; >..<] = []                 // the document: the caller's
var st = gui.editor_state_of(&text)       // what the editor keeps about it
loop {
    gui.frame_fonts(&mut ui, &fonts, w, h, scale)
    let ed = gui.editor(&mut ui, &mut text, &mut st, &gui.editor_opts())
    gui.arrange(&mut ui)
    gui.interact_begin(&mut ui)                          // pass 2a: the frame's widgets
    gui.editor_input(&mut ui, ed, &mut text, &mut st)    // and its editor
    gui.interact_end(&mut ui)
    gui.draw.render_main(&ui, &mut r)
    gui.draw.editor(&ui, &mut r, ed, &text, &st)         // the text, in its box
    gui.draw.render_overlays(&ui, &mut r)
    if gui.changed(&ui, ed) { dirty = true }
}
```

The text is a parameter and never a field: a growing array as a struct's own field is not something Gyr's IR lowers, and a reference to one (which a struct may now hold) loses its data stack when it is passed on through a container or through a chain of specializing calls, so a document is not one value and a frame keeps no reference to one. What the editor keeps between frames is a second value the caller owns, `gui.EditorState` (`gui.editor_state()`, `gui.editor_state_of(text)`, `gui.editor_reset(&mut st, text)`): the caret and the selection, the scroll, the line count and the undo log, so a document keeps its place when the widgets around it are rebuilt and two panes may show one document with a caret each. It answers the keys a code editor answers (the arrows; word and line jumps with Option and Command; Page Up and Down; Home and End; Return with the line's indentation; Tab to the next stop, which the editor takes instead of moving the focus, Escape giving the focus up; Backspace and Delete by character, word or line; select all; the clipboard; undo and redo), the mouse (click, drag, double click for a word, triple for a line), the wheel, and an input method's marked text. Undo is a log of the edits themselves (what was cut, what was put in) in a pool of `EDIT_UNDO_BYTES` (4096) bytes with `EDIT_UNDO_MAX` (32) records, so text of any size has a history; typing and pasting runs coalesce into one step, and an edit that does not fit drops the history rather than the text. `gui.editor_lines`, `gui.editor_caret`, `gui.editor_selection` and `gui.editor_reveal` are what it answers.

#### The window's side: `gui.Host`

A desktop program that is mostly idle does the same around every frame: wait for an event when nothing changed, feed every event that came, follow the window's size and scale, give the window the pointer shape and the input method rectangle the frame asked for, and stop when it asks to close. `gui.Host` is that state and `gui.wait` the loop:

```gyr
var (w, dev) = match await gfx.open_window("demo", 900, 640) { Ok(p) => p, Err(e) => ... }
var r = match gfx.new(&mut dev) { Ok(r) => r, Err(e) => { gfx.close_window(dev, w); ... } }
var h = gui.host(&w)
while await gui.wait(&mut h, &mut ui, &mut w) {    // false once the window asked to close
    while let Some(e) = gui.event(&mut h) { ... }  // what came, already fed to ui
    draw.begin(&mut ui, &mut r, &h, &font)         // gfx.begin, the clear, gui.frame
    ...
    await draw.end(&mut ui, &mut r)                // arrange, interact, draw, gfx.end, present
}
gfx.close_all(r, dev, w)
```

`wait` returns at once for the first frame, after a frame whose widgets changed something (`gui.any_changed`) and when the program asked for one (`gui.redraw(&mut h)`: a file loaded, a menu command); while only an animation runs it lets the run loop take events for 4 ms; otherwise it parks in `await w.next()` until an event owes a frame. Every event does but a mouse move that changes nothing the last frame shows: `gui.event_owes(ui, &e)` (called before `e` is fed) is false for a move while the button is up and no drag is under way that leaves the mouse over the same widget, on the same side of a table header's resize grip and as much over the GUI as before (`gui.wants_mouse`), with no tooltip showing (a tooltip follows the mouse). `wait` feeds such a move to the GUI and waits on, so a mouse crossing a window costs a frame where it crosses into another widget and not one for each move; `gui.pump` does not count it as needing a frame. A move that owes nothing right after a move the Host kept takes that one's place among the events `gui.event` gives. `h.quit` is set by `Close` and `Quit`, and a program that asks first (unsaved changes) clears it again. The Host keeps `HOST_EVENTS_MAX` (64) events a frame for `gui.event` (what did not fit is fed to the GUI all the same and counted in `h.dropped`). `gui.pump` is the same with no waiting, for a program of several windows (below); `gui.host_of(w, h, scale)` and `gui.host_feed` (which says whether the event owed a frame) are a Host with no window, for tests.

#### Several windows

`std.win` opens up to `WINDOWS_MAX` (8) windows, and a window's events are its own queue. A program with more than one window gives each its own `gpu.Gpu`, `gfx.Renderer` and `gui.Ui` (a renderer holds a reference to its device, so a struct cannot hold both), and drains them in one loop: `win.poll(&mut w)` takes what a window has without waiting, and `os.runloop.wait_event(microseconds, false)` waits for the next event of any window when there is nothing left to draw (`await w.next()` parks on one window at a time, which is what a program with an executor does). What the windows share is the program's own state: `lib/gui/examples/windows` edits a text in one window and shows it read-only in another, repainting the second when the first changes it (type-checked on every machine, built and linked on a Mac). A `std.win` `Window` is affine: closing one window of a program that keeps the others open means taking it out of the variable that holds it.

Two ways to run it. Event-driven, for desktop apps that are mostly idle: feed every event that came before drawing the next frame (`win.poll` until it is empty: a frame for each event falls behind a moving mouse, and an animation's frames must not keep the events waiting), redraw when something changed, and wait in `await w.next()` for the next one (`lib/gui/examples/widgets` for the compact starter set; `lib/gui/examples/studio` for a full desktop application combining the widget suite, overlays, embedded canvas viewport, light/dark theme switching, and `std.win` native menus, open/save/confirm dialogs, and file drag-and-drop). Inside `lib/game`'s loop, for a debug panel or HUD over the game's frame: `game.begin` takes the window's events, the frame's events are fed to the GUI (`gui.feed` over `game.next_event`, or `gui.feed_game` for Raylib's per-frame sets), and the GUI's draws go through `game.renderer(&mut g)` between the game's own draws and `await game.end` (`lib/gui/examples/hud`).

`gyr test lib/gui/tests` runs its tests natively (layout resolution, state table and ids, undo/redo, overlays, widgets against fed events, a table's columns, sort, resize and selection and the sorts of the caller's rows, a drag and its drop, the easing of a hover, a press, a toggle and a popup, a program's own tween, and a scroll area's coasting; the editor's own parts — what it keeps, the text it walks, the cells it lays a line out in — and the editor driven against a document the test owns: typing, the caret, the selection and the clipboard, undo and redo, the mouse, the wheel, a read-only editor, a document of 20,000 lines, and two panes on one text; `end_of` and what the report names, a style's chain and the presets, the inspector's text and key, and `gui.test` itself; none of it needs a window or a GPU). `test/gui/run.sh` holds a debug build's stderr to a golden (`test/gui/debug`: containers left open, an end too many, `end_of` past a container left open, a cap, and a query before pass 2, said once), type-checks all four examples (`widgets`, `hud`, `studio`, `windows`), builds and links `studio` and `windows` on macOS, type-checks the frame benchmark `lib/gui/bench` and runs it for a few frames on a Mac, and holds two headless frames to a golden on msl and spirv (their boxes, rectangles, and read-back pixels): one of the widgets and an editor, one of a table and a drag in progress.

`lib/gui/bench` times a frame: the `studio` example's frame (its Scene, Text, List and Table tabs, and the Scene tab again with the state table full) declared, laid out, answered and drawn by an offscreen renderer with no window, the mouse moving a few pixels before each frame. `cd lib/gui/bench && gyr run . -- FRAMES [CASE]` prints each phase's mean and 90th percentile in microseconds (`declare`, `arrange`, `interact`, `draw`, `flush`, their `total`, and `submit`, the GPU's part, outside the total) and how many of the mouse's moves owed a frame by `gui.event_owes`.

## Hardware abstraction layer (`std/hal/`)

`std/hal/` separates portable traits from target-specific code:

- `std/hal/traits/` defines `I2cBus`, `SpiBus`, `UartTx`, `UartRx`, `Hci`, `Pin` modes, `Pwm`, `Dma`, and `Program`.
- `std/hal/devices/<part>/` holds each microcontroller's `manifest.gyr`, register map (`regs.gyr`), and HAL implementations.
- `std/hal/hosts/<host>/` holds each host platform's `manifest.gyr` and syscall or import definitions.
- `std/hal/linux/` implements `hal.traits` over Linux kernel interfaces (`/dev/gpiochip`, `/dev/i2c-*`, `/dev/spidev`, TTY) so bare-metal drivers run on Linux boards.
- `std/hal/accel/` holds hardware implementations of `Sha256`, `Aes128`, `Rng`, and `Crc32`.
- `std/hal/engines/` holds compile-time lowering passes for `pio`, `cpu`, `msl`, `spirv`, and `cpu_lanes`.
- `std/hal/arch/` holds architecture startup, interrupt glue, and ESP32 blob bindings (`esp_osi`, `esp_ble`, `esp_wifi`).

## Built-in drivers (`std/drivers/`)

Each driver under `std/drivers/` is a self-contained package with its own `gyr.toml`, `src/`, `tests/`, and `examples/`.

| Driver | Tier | Requires | What it drives | Budgeted examples |
|---|---|---|---|---|
| `sht40` | 0 | `hal.I2cBus` | Sensirion SHT40 temperature and humidity sensor | ATtiny85 (`600 B` driver budget), ESP32-C3, Linux `i2c-stub` |
| `aht20` | 0 | `hal.I2cBus` | AHT20 temperature and humidity sensor | ATtiny85, ATmega328P |
| `ws2812` | 0 | `programs \| exact-timing` | WS2812 LED strips via PIO on RP2 parts or CPU engine on AVR | ATmega328P (`750 B`), RP2040 (`200 B`), RP2350 (`200 B`) |
| `ble` | 0 | `hal.Hci` | BLE advertiser over HCI (runs over ESP32-C3 VHCI blob or mock controller) | ESP32-C3 BLE beacon |

Run `gyr size --driver sht40` or `gyr size --driver ws2812` to verify a driver's byte count against its `[size]` budget.

## Testing helpers (`std.test`)

`std.test` provides mock transports for deterministic testing under `gyr test`:

- `std.test.pipe` provides in-memory async byte pipes.
- `std.test.loopback` provides a loopback network interface.
- `std.test.net` provides a mock packet device.
