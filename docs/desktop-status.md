# GUI, graphics and games status

The next release priority is native desktop validation. The macOS workspace
ran successfully, and the Windows and Linux binaries cross-built. Runtime
results for those two platforms are still outstanding.

## What changed

| Phase | Available in this checkout | Remaining limits |
|---|---|---|
| Correctness | UTF-8 caret fixes, Unicode 17 grapheme navigation, visual movement in bidirectional fields, CRLF handling, single-frame animation completion, deterministic graphics fuzz shards and a docked GUI rendering golden | The monospace document editor still uses logical order and fixed cells. Mixed-direction fields use a single caret position per byte boundary. |
| [Desktop platforms](desktop.md) | Linux X11 and Wayland windows, Vulkan surfaces, clipboard, cursors, IME, gamepads and audio via SDL 3.2+. macOS exposes semantic controls and press actions to AppKit. | Windows UI Automation and Linux AT-SPI adapters are missing. The macOS bridge lacks editable text ranges. Linux native menus, file dialogs and desktop file actions remain incomplete. |
| [Graphics](graphics.md) | Paths, SVG icons, sprite atlas packing, ordered font fallback, script-aware shaping, blur, compositing and frame statistics | SVG supports flat icons. Fills use masks up to 256 pixels per dimension. Shaping covers a subset of OpenType. |
| [Desktop GUI](stdlib.md#desktop-components) | Docked tabs, component styling, an inspector, sortable and filterable grids, styled spans, Markdown display, cross-window drag transfers, shortcut routing and app initialization | Applications arrange the panes. A workspace holds eight panes and 32 tabs. Markdown supports a display subset. Drag transfers stay within one process. |
| [2D games](game.md) | Actions, a byte asset cache, scene transitions, particles, collision handling, Tiled and LDtk import, PCM streaming and an F3 debugging overlay in Arena | Physics supports translating circles and axis-aligned boxes with discrete collision detection. Maps have layer and encoding restrictions. The built-in streaming decoder accepts PCM16 WAV. |

## Verification

The six library suites passed 439 tests across GUI, graphics, games, audio,
canvas and images. The macOS integration runs included 19 GUI checks, 11 GPU
checks, six game checks and four graphics checks. Offscreen checks covered
Metal and Vulkan through MoltenVK. The workspace passed its three-frame
headless and native smoke modes. Nine Windows examples and the Windows
smoke executable cross-built, as did the Linux workspace and smoke executable
on x86-64 and AArch64. The host checks and formatting check passed.

These are local measurements on an Apple M5. GUI CPU figures are trimmed
means over 300 timed frames. GPU submission and waiting are measured
separately. The sprite workloads use 60 frames and arithmetic means.
Timings depend on system load.

| Offscreen workload | CPU per frame | Submission and wait | Dropped work |
|---|---:|---:|---:|
| 1,500 labels | 1.18 ms | 0.68 ms | 0 |
| Scrolling a 100,000-line document | 0.32 ms | 0.82 ms | 0 |
| 32,768 sprites, one draw | 0.61 ms | 0.63 ms | 0 |
| 32,768 sprites, 128 draws | 0.70 ms | 1.41 ms | 0 |

## Document drawing

The original 4.05 ms draw measurement included a scan from the viewport
to the caret at the end of the document. The gutter used that scan to
choose which line number to highlight. It now checks the caret against
each visible line's byte range, including wrapped lines. Bracket matching
runs once per focused view with an empty selection.

On the same compiler, alternating the old and new binaries gave the
following medians of three 300-frame runs per version. The trimmed mean
draw time fell from 3.66 ms to 0.29 ms. Total CPU time fell from 3.73 ms
to 0.32 ms, with 1,544 quads in both versions. These measurements exclude
GPU submission and waiting. The offscreen regression test checks the
gutter at a wrapped line's start and end, on the next line, and with
the caret outside the viewport.

## Where to continue

1. Run the [desktop workflow](../.github/workflows/desktop.yml) under Xvfb
   and Weston. Exercise real clipboard ownership, IME candidate positioning,
   controller hot-plug and audio output in interactive Linux sessions.
   The workflow uses a dummy audio device.
2. Run the Windows smoke on the three [labelled GPU runners](desktop.md#tests).
   Record the selected vendor, driver and pixel checks for AMD, Intel and
   NVIDIA. Check drag destinations with partly overlapping windows.
3. Verify keyboard focus and press actions with VoiceOver. Add editable
   ranges and native Windows and Linux accessibility adapters to the
   shared semantic snapshot.
4. Measure long, horizontally scrolled lines and syntax highlighting
   separately from the short-line scrolling workload. Add mixed-direction
   document tests before changing the monospace editor's navigation model.

## Reproduce locally

With a built compiler on the path, use the following commands on a Mac
with Metal. The workspace smoke opens a window and exits after three frames.

```sh
./test/run.sh gui gfx game gpu audio canvas img desktop
gyr run examples/workspace -- --headless
gyr run examples/workspace -- --smoke
gyr run lib/gui/bench -- 300 dense
gyr run lib/gui/bench -- 300 document
gyr run lib/game/bench
```
