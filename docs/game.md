# 2D game development

## First game

```sh
gyr new orbit --template game2d
cd orbit
gyr run --watch
gyr build --release --bundle
```

Move the circle with Left and Right. Escape quits. Source edits restart the
process under `--watch`. Use the live asset APIs below to keep a running world
intact while editing content. For a full example run `gyr run examples/relay`
from the repository root. See [Night Relay](../examples/relay/README.md) for
controls and automated gameplay checks.

For a [shared mobile game](mobile.md), run `gyr new rally --template game2d --target android`.
Use `gyr run rally` for Android or `gyr run rally --target ios-sim-aarch64`
for Simulator. Drag to move the paddle, pinch to resize it and hold to
restart. See [iOS games and overlays](ios.md#games-and-overlays) for touch
coordinates, gestures and safe-area layout.

Add `game = { lib = "game" }` under `[deps]`. Add `audio = { lib = "audio" }` for playback on desktop, [Android](android.md#shared-mobile-apis) or [iOS](ios.md#audio-playback). The [game loop](stdlib.md#libgame) owns the current renderer, input and frame clock. The following modules keep their state in values owned by the application. This lets a simulation test run without a window or GPU.

## Input and fixed steps

Give each action a numeric constant. `game.actions.Map` takes 64 action slots and 128 total bindings. Each bind returns false for an out-of-range action or device, a bad dead zone or exhausted capacity. The strongest active binding determines the action's value. Digital sources map to zero or one. `bind_axis` selects one half of a controller axis and rescales the range beyond the dead zone to 0–1. Use opposite actions for left and right.

```gyr
use game.actions
use game.{Key, GamepadButton}

const JUMP: usize = 0

// During initialization
var controls = actions.new()
let _ = actions.bind_key(&mut controls, JUMP, Key.Space)
let _ = actions.bind_gamepad(&mut controls, JUMP, 0, GamepadButton.South)
game.set_fixed_timestep(&mut g, 1.0 / 60.0)

// After game.begin
actions.update(&mut controls, &g.input)
for _ in 0..game.fixed_steps(&mut g) {
    if actions.consume(&mut controls, JUMP) { jump() }
    simulate()
}
```

Sample once per render frame. `pressed`, `down`, `released` and `value` describe that frame. Keyboard and mouse taps that begin and end in the same frame set both edge flags and leave `down` false. The underlying polling API keeps its original semantics. `consume` takes one stored press, even after frames with zero simulation steps. Multiple presses before a consume coalesce. Call `discard_pending` when switching input contexts. `unbind` clears one slot, its bindings and pending press. The [Arena example](../examples/arena/src/main.gyr) uses keyboard, mouse and controller bindings together.

### Input profiles, replay and simulation time

`actions.rebind_key` replaces the first keyboard binding of an action while
preserving mouse and controller mappings. `actions.bind_menu` installs a
confirm/cancel pair for a controller with the SouthConfirm or EastConfirm
profile. Call `win.set_rumble(index, low, high)` with u16 motor strengths.
Stop with two zeroes when feedback ends, on pause and before closing.
SDL on Linux limits a request to 60 seconds. Windows uses XInput.
macOS and embedded backends currently return false.

For [iPhone haptics](ios.md#haptic-feedback), call
`game.haptic(&g, game.Haptic.Impact(0.7))` once at the moment of collision.
`game.prepare_haptic(&g, game.Haptic.Impact(0.7))` can reduce latency if
called as the objects approach. Both return `false` on desktop, in
Simulator and in headless games. Controller rumble is independent.

Call `clock.pause`, `clock.set_rate` and `clock.single_step` on `&mut g.clock`.
They affect fixed simulation ticks only. A paused single step is consumed
once. The simulation rate is clamped to 0–16. Use pause for a true stop.
FPS and wall time remain available. `game.debug.controls(&mut g)` handles
F6 to pause, F7 to step and F8 to cycle speed. Call after begin. Use
`debug.pick` inside the world camera and `debug.inspector` in screen space
to inspect a selected collider. The selection is a slice index, so clear
it when changing worlds or reordering bodies.

Use one `game.replay.capture(&mut controls)` per simulation tick to take
all 64 analog action values plus held and buffered press masks. This
consumes the pending presses. Drive both live and recorded simulations
with these frames. Create a tape with `replay.new()`, assign its initial
RNG seed, then call `replay.record(&mut tape, frame, limit)`. A full tape
returns false. Reset the world and RNG, call `rewind`, and read `next`
until it returns None. This is in-memory action replay. Include external
events and pointer coordinates separately if they affect the simulation.

## Scenes

`game.scene.new(id)` starts with one active scene. Request a `Command.Push(id)` to pause it and open another scene, or `Pop` to resume it. `Replace(id)` changes just the top scene, and `Restart` resets its elapsed time. The stack holds 16 layers. Requests return false for overflow, a pop of the root or a second pending command. Each `scene.step(&mut stack, dt)` commits the pending command, advances only the new top's time and returns the command for application-specific setup and cleanup. Draw `scene.layers(&stack)` back to front.

## Asset lifetimes

`game.assets.new()` creates a reference-counted source byte cache. `assets.load(&mut cache, path)` loads a file and `assets.add(&mut cache, key, data)` inserts generated bytes. Keys compare byte for byte. Repeated loads with a matching key reuse the first entry and acquire one more reference. Release each acquired handle once. A handle copy alone adds no reference.

```gyr
var cache = assets.new()
let id = assets.load(&mut cache, "atlas.png").unwrap()
let texture = game.load_texture_bytes(&mut g, assets.get(&cache, id).unwrap()).unwrap()
let _ = assets.release(&mut cache, id)
```

The cache holds up to 1024 entries and starts with a 64 MiB limit on key and data bytes. Set an application limit with `set_budget`. The final `release` compacts the byte store and invalidates the handle. Always reacquire slices with `get` after a mutation. Keep the texture until its draws have completed, then call `texture.release_texture()`. The same byte cache supports `audio.load_wav_bytes` and `codec.load_bytes`. Audio clip handles have their own `audio.unload` lifetime.

### Live files and sprite packing

Poll at a modest interval before drawing, with a reusable
`[u8; >..<]` scratch array. `assets.poll(&cache, handle, &mut scratch)`
reads the path used as the key and reports a byte change. Decode first,
then call `assets.replace` on success. A changed size can move other
slices, but handles remain valid. Missing files and budget failures
leave the published version alone. To watch a file that has yet to
appear, add the path with empty initial data. To track the inputs of a
derived resource, call `assets.track` on a set from `assets.dependencies()`
for each handle at build time. `assets.dirty` detects edits and release.
Reset the set before rebuilding if its dependency list changed.

- `game.live.texture` decodes and uploads a same-sized RGBA8 replacement.
  Resize by creating a new texture and retiring the old one.
- `game.live.tiles` reads Tiled or LDtk JSON into a caller-provided node
  tape, validates the requested layer and replaces the tile IDs. Use
  the returned map dimensions only on a successful change.
- [Arena](../examples/arena/src/main.gyr) checks `assets/sheet.png`
  (128 × 64) and `assets/shot.wav` every 30 frames. Its generated art
  and audio remain usable when no overrides are installed.
- [Shader reload](graphics.md) uses emitted shader files and
  `sh.reload(path)`. The [plasma example](../examples/plasma/src/main.gyr)
  shows the polling order. Use `tools/watch-shaders.sh PROJECT OUT`.

Pack RGBA sprites with one duplicated texel around each region. Output
is a 2048 × 2048 PNG and a JSON array of `[x,y,width,height]` entries in
argument order. The command fails if the page fills. After parsing the
JSON, call `game.atlas.regions(root, 2048, 2048, &mut regions)` and
pass the resulting regions to `gfx.draw_region`. Invalid rectangles
leave the previously loaded regions untouched.

```sh
gyr run lib/game/atlas -- sheet.png regions.json hero.png gem.png
```

## Map files

Parse JSON with `encoding.json.parse` into a caller-provided node tape. Both `game.maps` importers write row-major IDs into a supplied `&mut [u16]` and return a `game.sprite.Tilemap`. Give the result and the used prefix of the array to `game.draw_tilemap`. ID zero means empty and positive ID n means sheet frame n − 1. Invalid input leaves the tile array untouched.

- `maps.tiled(root, layer_index, tileset_index, &mut tiles)` reads a finite orthogonal JSON tile layer with uncompressed integer data. Indices start at zero. The selected tileset's first global ID maps to one. The layer must use only this tileset. This entry point rejects infinite maps. Use `maps.tiled_chunk(root, layer, index, tileset, &mut tiles)` to load a single chunk of an infinite map. Its x and y are signed cell coordinates. Flips, rotations and compressed data are unsupported.
- `maps.ldtk(level, layer_index, &mut tiles)` accepts a level from `root.get("levels").at(i)` or an external level document. It reads Tiles, AutoLayer or IntGrid data. Tiles must be grid aligned, unique per cell and unflipped. IntGrid values are copied directly so a caller can use them for terrain logic. Use `maps.ldtk_entities(level, layer, &mut spawns)` for the defUid and local pixel coordinates of entity instances.
- Placement and tileset textures belong to the caller. Supply layer offsets to `draw_tilemap`.

## Simulation and particles

Use a small fixed timestep with `game.physics2d.step(&mut bodies, gravity, dt, &mut hits)`. A body has a centre, linear velocity and either a circle radius or box half-extents in world units. Supply positive dimensions and positive mass for moving bodies. Zero mass creates a static collider. The step integrates velocity and position, sorts bounds along x, checks overlapping candidates, and resolves penetration and impulses with restitution (`bounce`) and friction. Each hit contains two indices and the contact before correction. Its normal points from the first body to the second. Group and mask bits must match in both directions. Set `sensor` for overlap events without response. This discrete, single-pass solver supports translation only. Fast bodies can cross thin walls in one step. Subdivide such steps and collect hits after each one.

`game.particles.emitter(seed)` provides deterministic speed, lifetime, spread, radius and colour controls. Set `origin`, `gravity` and `rate` as needed. Angles are in radians and durations are in seconds. Use a growing `[particles.Particle; >..<]` array with `particles.emit(&mut e, &mut ps, dt, limit)` for continuous emission or `burst(&mut e, &mut ps, count, limit)` for an explosion. Each call returns how many fit under the shared limit. `particles.step(&mut ps, dt)` integrates motion and removes expired particles in order. `game.draw_particles(&mut g, &ps)` draws their interpolated circles with the current blend and camera.

### Sweeps, platforms and angular dynamics

Use `physics2d.overlaps` for current contacts. `raycast` and `cast` return
the nearest impact along a displacement, with a fraction in 0–1, the
moving centre at contact and the outward surface normal. Rays include
sensors. Shape casts exclude them by default. Keep the mover out of the
target slice. `advance` performs continuous translation against static
circles and boxes with up to four impacts per tick. Apply gravity before
calling it. For many discrete bodies, reuse a `physics2d.workspace()`
and call `integrate` to avoid rebuilding scratch storage each step.

`game.platform` uses positive y down, solid colliders and one-way floor
segments. Give `step` horizontal input in −1…1, a jump press and a
drop-through flag. The feet use a centre probe on sloped surfaces.
Pass moving floors at their start-of-tick positions, keeping their indices
stable. The controller applies their velocity and supports buffered jumps
and a short grace period after leaving a ledge. See
[Ascent](../examples/relay/src/ascent/ascent.gyr).

`game.rigid` simulates rotating polygons. Supply mass, inertia and
strictly convex local vertices in winding order, at most 16 per fixture.
Attach multiple fixtures to the same body index for compound shapes.
Zero mass fixes a body and zero inertia locks rotation. Apply impulses
at world points. Use `Distance(rest)`, `Spring(rest, stiffness, damping)`,
`Hinge` or `Motor(rate, torque)` joints with local anchors. The motor
controls relative angular speed. Add a hinge separately to lock position.
Bodies sleep after half a second below the velocity threshold. Use
`wake` after external pose changes. This solver uses a discrete sweep
and a single contact point per pair. Substep fast rotations and stiff
springs. Tall stacks and long constraint chains may drift.

## Gameplay libraries

| Module | Usage |
| --- | --- |
| `game.entity` | Spawn generation-checked IDs, index parallel component arrays by slot, and iterate the dense live slice. Removal swaps in the last ID. |
| `game.spatial` | Configure a positive cell size and bucket count, clear and insert point IDs each tick, then query an exact circular neighbourhood with `nearby`. |
| `game.navigation` | Four-neighbour A* returns a path including both endpoints. Reverse BFS writes a flow field of next cell indices and BLOCKED for unreachable cells. Grids are row-major u16 with zero open. |
| `game.tween` | Use `new`, `step` and `retarget` for scalar animation. Choose Linear, QuadIn, QuadOut, Smooth, Sine or BackOut. |
| `game.animation` | Transition between sprite states. Each step reports the previous and current frame, blend weight, loop count and one-shot completion. Use `crossings` for repeated timing cues, `sample` for eased bone keyframes, and `skeleton` to transform a parent-first rig into world space. |
| `game.dialogue` | Validate a graph of nodes and choices. Gate choices on flags and grant flags on selection. Look up localized strings by ID with fallback. |
| `game.save` | Atomically write and read a versioned payload up to 16 MiB. Check the version, length and checksum before replacing user data. The game defines the payload format and migrations. |

## Rendering and effects

`gfx.new` and `gfx.new_offscreen` default to 65,536 quads. Use
`gfx.with_capacity` or `gfx.offscreen_with_capacity` to choose 1–1,048,576
quads depending on available device memory. Both alternating buffers
use the requested size. Query `gfx.capacity` and monitor dropped draws.

Load `game.effects.composite` once. `effects.apply` takes the device,
loaded shader, linear clamp sampler, source, auxiliary texture, output
and effect. Keep output separate and the same size as the source.
Use linear, premultiplied images. Grade takes RGB multipliers and saturation.
Trail blends with the previous frame. Distort takes UV scales and reads
the red and green channels of a displacement map. Glow adds another
image. `effects.bloom` uses two extra scratch textures and a loaded
`gfx.post.filter` for highlight extraction, separable blur and addition.

`game.lighting.point` builds an effect with UV position, light height
and radius in screen heights, intensity and ambient level. The auxiliary
texture encodes XYZ normals in RGB and occlusion in alpha. The shader
takes 15 shadow samples along the light ray. Thin occluders may be missed.
See the [offscreen tests](../test/game/check/src/main.gyr).

## Audio groups

`audio.bus.play` groups clip voices. Adjust group volume with `set_gain`
and call `crossfade` with progress 0–1 on two groups for an equal-power
fade. `spatial(listener, source, radius)` gives attenuation and stereo pan.
Apply them when playing a clip or when updating a moving voice. These
groups run on the game thread and do not route the streamed PCM queue.

## Streaming audio

The `audio.stream` reader plays PCM16 mono or stereo WAV files through an 8 KiB read buffer. It resamples to 44.1 kHz stereo. The game thread reads from the file and fills a 16,384-sample queue, about 186 ms of stereo, mixed alongside clips. Keep the same file open through playback. Set `track.volume` and `track.looping` on the reader.

```gyr
let music = file.open("music.wav").unwrap()
var track = stream.wav(&music).unwrap()
track.looping = true
while game.begin(&mut g) {
    let _ = stream.pump(&mut track, &music, &mut audio_out).unwrap()
    // simulate and draw
    await game.end(&mut g)
}
audio.clear_queue(&mut audio_out)
file.close(music).unwrap()
```

For non-looping tracks, `stream.finished` signals the end of decoding. Wait for `audio.queued(&audio_out) == 0` to drain the mixer queue. Hardware buffers may still be playing. For an immediate restart clear the queue and call `stream.rewind`. `audio.stop_all` also clears the queue. A custom decoder can feed `audio.queue_pcm` directly. Counts are individual interleaved samples. Retry an unaccepted suffix on the next update. Use one producer per device.

## Compressed audio

Use `audio.codec` to load or save mono and stereo FLAC, MP3, Ogg Vorbis and Ogg Opus. Use `audio.music` for long tracks. All four encoders and decoders are written in Gyr and operate on byte slices. The file adapter maps the compressed input read-only. Keep the underlying file intact until you close the reader. The playback and recording devices still use their platform audio APIs.

| Module | Decoder | Encoder |
| --- | --- | --- |
| `audio.flac` | Native FLAC, constant, verbatim, fixed and LPC subframes, up to 32 bits | 16-bit PCM |
| `audio.mp3` | MPEG-1, MPEG-2 and MPEG-2.5 Layer III, including VBR and the bit reservoir. Free-format bitrates are unsupported | Fixed bitrate, long blocks and a gapless header |
| `audio.vorbis` | Ogg Vorbis I, floors 0 and 1, residues 0–2 and channel coupling | Fixed 1,024-sample windows and independent channels |
| `audio.opus` | Ogg Opus mapping family 0, SILK, hybrid and CELT, output at 48 kHz | Full-band CELT, 5 ms frames at 48 kHz |

The Ogg reader accepts a single logical stream, verifies page CRCs and limits packets to 16 MiB. The Vorbis reader bounds setup data at 65,536 tree slots and 65,536 lookup multiplicands. The lossy encoders use fixed strategies, so file sizes and fidelity can differ from other encoders. There are no quality or bitrate controls.

For direct access, each format module provides `decode(data, &mut samples)` and `encode(rate, channels, &samples, &mut bytes)`. Both append to caller-owned arrays. Use `codec.detect(data)` to identify a format or `codec.decode(data, &mut samples)` to dispatch automatically. To select the output format at runtime, call `codec.encode(format, rate, channels, &samples, &mut bytes)`. Opus encoding requires 48 kHz input.

With `use audio.codec` and `use audio.music`, a short clip and a streaming track can share a device.

```gyr
let bell = codec.load(&mut audio_out, "bell.flac").unwrap()
let _ = audio.play_sound(&mut audio_out, bell)
var track = music.open("theme.opus").unwrap()
track.looping = true
track.volume = 0.6
while game.begin(&mut g) {
    let _ = music.pump(&mut track, &mut audio_out).unwrap()
    await game.end(&mut g)
}
music.close(track)
audio.clear_queue(&mut audio_out)
audio.unload(&mut audio_out, bell)
```

`music.read` resamples to 44.1 kHz stereo with linear interpolation and 2,048 samples of decoded lookahead. `music.pump` fills the same queue as WAV streaming. Call it regularly from the game thread. `music.finished` signals the end of decoding. `music.rewind` seeks to the start. Close each track once, including after a read error.

For source-rate PCM, `codec.decode_file(path, &mut samples)` appends interleaved floats and returns `wav.Info`. Whole clips have a limit of 16,777,216 samples. The byte variants `codec.decode(data, &mut samples)` and `codec.load_bytes(&mut audio_out, data)` decode directly from memory. For incremental access use `codec.open`, inspect `codec.format`, `codec.channels` and `codec.sample_rate`, then call `codec.read` with room for at least one frame. It returns a sample count, zero at EOF. Use `codec.rewind` to start again and `codec.close` to release the file.

`codec.write(path, format, rate, channels, &samples)` creates or replaces a file. Choose `codec.Format.Flac` for lossless storage of 16-bit PCM or `Mp3`, `Vorbis` or `Opus` for lossy encoding. Supply complete frames at a rate supported by the encoder. The Opus encoder requires 48 kHz. Encoding clamps floats to the range −1 to 1. For long recordings use `codec.create`, `codec.append` and `codec.finish` to write in blocks.

## Recording and effects

On iOS, set [the microphone purpose string](ios.md#microphone-input)
and wait for `record.request_permission()` to return true before opening
the recorder. Playback works without microphone access.

`use audio.record` gives access to the default microphone. Request microphone permission in the host application before opening it. macOS app bundles need an `NSMicrophoneUsageDescription`. One recorder can run independently of playback. Its nonblocking FIFO holds 32,768 mono samples at 44.1 kHz, about 743 ms. Drain it every frame. When full, it drops incoming samples and counts them in `record.dropped`. `record.failed` indicates a backend error.

```gyr
var mic = record.open().unwrap()
var writer = codec.create("take.flac", codec.Format.Flac, record.SAMPLE_RATE, 1).unwrap()
var buf: [f32; 4096] = [0.0; 4096]
while game.begin(&mut g) {
    let n = record.read(&mut mic, &mut buf)
    if n > 0 { codec.append(&mut writer, &buf[0..n]).unwrap() }
    await game.end(&mut g)
}
record.close(mic)
codec.finish(writer).unwrap()
```

In an application that handles errors, close the recorder and finish the writer on every exit path. For a short recording you can collect samples and use `wav.encode_pcm16`. Tests can use `record.buffered()` and `record.feed` to exercise the same FIFO without microphone access.

Effects process the sum of voices and queued audio before master volume and clipping. Start with `audio.BYPASS` and enable just the stages you want.

```gyr
var fx = audio.BYPASS
fx.drive = 1.5
fx.low_pass_hz = 6000.0
fx.delay_frames = audio.OUTPUT_RATE as usize / 4
fx.echo = 0.3
fx.feedback = 0.4
audio.set_effects(&mut audio_out, fx)
```

The chain applies soft saturation (drive 0–32), a one-pole low-pass filter (cutoff in Hz, zero disables it), then stereo echo. Delay ranges from 1 to 16,384 frames, echo gain from 0 to 1 and feedback from 0 to 0.95. Zero delay or gain disables echo. Each mixer reserves 128 KiB for the delay. Changing delay length clears its history. `audio.stop_all` clears the tails and keeps the settings. Pass `audio.BYPASS` to disable all stages. For offline processing initialize `var state = effects.EMPTY`, call `effects.configure(&mut state, rate, fx)` and pass successive interleaved stereo buffers to `effects.process(&mut state, &mut buf)`. Offline output can exceed full scale.

## Debugging and benchmark

Press F3 in Arena to toggle collision shapes and a frame-time graph. For your own game, create `game.debug.monitor` once. Call `debug.bodies` inside the world camera, `debug.overlay` in screen space with a font set, and `debug.sample` after `game.end`. The 120-frame graph shows the most recent intervals up to 40 ms with a 60 Hz guide. Draw counts include flushed batches and the previous frame's overlay.

Run `gyr run lib/game/bench` to time 10,000 moving entities with a
spatial hash and 1,000 circles in 500 colliding pairs. The GPU cases
draw 32,768 sprites with one or 128 draws and 100,000 sprites in one
draw. They check counts and drops on every frame, warm up ten frames
and report means over sixty. CPU recording and submission including
the GPU wait are separate. Use `gyr run examples/relay -- --bench` for
a scripted 1080p game workload. These measurements exclude real display
presentation and audio. Timings are descriptive, with no machine-specific
CI threshold. Run `gyr test lib/game/tests` and `gyr test lib/audio/tests`
for deterministic checks.

### Reference measurements

On an Apple M5 running macOS with Metal, the release build of Night
Relay measured **0.292 ms median, 0.675 ms p99 and 0.846 ms maximum**
over 1,200 scripted Swarm frames after 60 warm-up frames. The peak
memory footprint reported by `/usr/bin/time -l` was 73.6 MB during
that run. The benchmark includes simulation and offscreen rendering.
Window presentation, input latency, audio and idle memory need separate
measurements on the intended hardware.

On the same machine the sprite benchmark averaged 1.87 ms to record
100,000 small sprites and 1.41 ms to submit and wait. They shared a
texture and used one draw. Larger sprites, more overdraw, texture
changes and post-processing change this cost.

The starter built to 266,912 bytes on macOS. Seven warm builds after
changing the starting position took a median of 370 ms with the test
suite idle and 597 ms with tests running. This times the compiler
invocation through writing the executable. Watch polling, startup
and loading the first frame add to iteration time.

Reproduce the measurements from the repository root with a release
compiler on your path. Choose a fresh output directory for each run.

```sh
gyr run lib/game/bench
gyr build --release --bundle examples/relay -o relay-bench
/usr/bin/time -l ./relay-bench/game --bench
gyr new orbit --template game2d
gyr build orbit -o orbit/game
# Change x in orbit/src/main.gyr before each timed rebuild.
time gyr build orbit -o orbit/game
```

## Desktop releases

`gyr build --release` selects the desktop speed optimizations. Add
`--bundle` to write a new directory containing `game` (Windows uses
`game.exe`) and a copy of the project's optional `assets/` tree.
Use `-o DIR` to set the output directory. The default adds `.dist` to
the executable name. Start the game with that directory as its working
directory for relative asset paths. The copier supports regular files
and directories up to 32 levels deep. It refuses existing outputs and
symbolic links. A failed copy may leave a partial directory.

```sh
GYR=build-sh/gyr tools/game-release.sh examples/relay build-relay
```

This creates a directory and tar.gz for each supported desktop host.
Pass explicit host names after the output directory for a subset.
[Desktop prerequisites](desktop.md) still apply. For macOS application
bundles see [the packaging guide](toolchain.md#shipping-a-macos-program-as-an-application-bundle).
