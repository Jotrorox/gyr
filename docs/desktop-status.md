# GUI, graphics and games status

Desktop applications now build for macOS AArch64, Linux AArch64 and
x86-64, and Windows x86-64. Start with the [desktop guide](desktop.md)
or the [desktop project template](toolchain.md#desktop-applications).
The native checks below distinguish hardware from software rendering.

## What changed

| Area | Available in this checkout | Remaining limits |
|---|---|---|
| Documents | Gyr Code restores unsaved tabs and automatically opens files of 8 MiB or more in indexed windows. Background checkpoints preserve undo and redo after a crash. Studio validates and atomically saves JSON scenes. | Workspace recovery uses 16 process slots. Indexed drafts include undoable deleted text and need disk space for the edit history. |
| [Desktop platforms](desktop-os.md) | Prompts, file dialogs, reveal and trash, desktop menus, notifications, display information, launch activation, event-driven SDL waits and single-instance messaging | Linux shows an in-window menu when the shell cannot display one. Dialogs depend on installed desktop services. Wayland controls placement. |
| [Accessibility](accessibility.md) | Hierarchical controls, editable fields, focus and press actions through AppKit, UI Automation and AT-SPI | Windows edits a whole field with ValuePattern. Long documents publish a read-only excerpt. |
| [Text](desktop-text.md) | System discovery, script fallback, color emoji, visual bidirectional editing, incremental syntax painting and an [indexed piece table](large-documents.md) | Shaping depends on the available fonts. The indexed view has a single selection and unwrapped rows. |
| [Desktop GUI](gui-desktop.md) | Saved split trees, floating panels, detachable tabs, shared commands, system themes, pickers, inspection, scripted tests and reloadable layouts, themes, assets and shaders | A workspace holds eight panes and 32 panels. Live assets have an 8 KiB limit excluding shaders. |
| [Desktop transfers](clipboard-tray.md) | PNG and file clipboard data, copy-only outgoing file drags and tray actions | Tray availability depends on the desktop. Wayland drag gestures require a pointer seat. |
| [Graphics](graphics.md) | Paths, SVG icons, sprite atlas packing, blur, compositing and frame statistics | SVG supports flat icons. Fills use masks up to 256 pixels per dimension. |
| [2D games](game.md) | Actions, a byte asset cache, scene transitions, particles, collision handling, Tiled and LDtk import, PCM streaming and an F3 debugging overlay in Arena | Physics supports translating circles and axis-aligned boxes with discrete collision detection. Maps have layer and encoding restrictions. The built-in streaming decoder accepts PCM16 WAV. |

## Verification

| Environment | Checks run |
|---|---|
| Apple silicon, Metal and MoltenVK | GUI and graphics library tests, offscreen text and full-frame comparisons, AppKit focus, VoiceOver announcements, workspace windows and live reload. Gyr Code passed Developer ID signing, Apple notarization, ticket validation and Gatekeeper assessment after ZIP extraction. |
| Fedora AArch64 in Parallels, Mesa software Vulkan | Headless Code, Studio and Workspace, Xvfb and Weston windows, native cancel and save, indexed crash recovery and independent windows, desktop menu registration and activation, resize, dummy audio, GPU and screenshot checks, AT-SPI and Orca, X11 file drag, clipboard round trips and Linux bundle installation in a temporary directory |
| Windows 11 ARM64 in Parallels, x86-64 programs under emulation, SwiftShader | Headless Code, Studio and Workspace, detached window, UI Automation and NVDA, tray creation, IPC and window services, color glyphs, presentation mode changes, screenshot comparison and packaging |

The [screen reader checks](accessibility.md#screen-reader-checks) used
the widgets example. All three readers announced the text field and its
value, checkbox state, volume adjustment and button. The Linux menu
tests used a private AppMenu registrar and a Weston test module for the
KWin protocol. A live Plasma panel was outside that test.

The X11 and Wayland clipboard checks used private sessions. Weston with a
headless backend has no input seat, so the clipboard check used Weston
nested inside Xvfb. The X11 tray probe correctly reported no service.
Physical Windows GPU coverage is still outstanding.

The [document benchmark results](large-documents.md) include long lines,
large selections, syntax, annotations, bidirectional text and a million-line
piece table. The older measurements below are retained for comparison.

## Earlier measurements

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

1. Exercise IME candidate positioning, controller hot-plug, audio output,
   desktop notifications and portal file pickers in interactive sessions.
2. Run the Windows smoke on the three [labelled GPU runners](desktop.md#tests).
   Record the selected vendor, driver and pixel checks for AMD, Intel and
   NVIDIA. Check drag destinations with partly overlapping windows.
3. Extend the screen reader checks to long documents and platform-specific
   text ranges. Exercise Narrator and a live Plasma panel.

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
