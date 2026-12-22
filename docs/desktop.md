# Desktop backends and validation

The desktop libraries use the same `std.win` event queue and `std.gpu`
surface interface. Pick a host explicitly when building one of the
examples whose manifest defaults to macOS.

```sh
build/gyr build --host linux-x86_64 examples/widgets -o widgets
build/gyr build --host windows-x86_64 examples/arena -o arena.exe
```

## Linux

Install SDL 3.2 or newer (`libSDL3.so.0`), a Vulkan loader
(`libvulkan.so.1`) and a driver for your GPU. SDL must have support for
your display server. It selects the video driver at startup. To exercise
a particular session use `SDL_VIDEO_DRIVER=wayland` or
`SDL_VIDEO_DRIVER=x11`. Gyr's x86-64 and AArch64 Linux manifests both
link the SDL bindings on demand. A program that uses only the window
event queue, scan codes or text helpers can still link statically.

SDL provides window creation, Vulkan surface extensions, resizing, DPI,
clipboard, cursor shape and relative mode, IME composition and candidate
positioning, file drops and up to four gamepads. The device backend in
`lib/audio` feeds the mixer to an SDL playback stream as 44.1 kHz stereo
floats. SDL also converts the default recording device to 44.1 kHz mono
floats. Set `SDL_AUDIO_DRIVER=dummy` to exercise both streams silently.
The Linux desktop smoke test checks capture only after SDL confirms that
the active audio driver is the dummy driver.

Linux's asynchronous window wait currently checks SDL every 8 ms while
the full executor is running. A synchronous wait can sleep in SDL.
Fullscreen uses the desktop mode. On Linux, `win.menu_add` registers
printable ASCII shortcuts with Ctrl or Alt and optional Shift. Command
maps to Ctrl. A matching key press delivers `Event.Menu(id)` to the active
window. Native file dialogs, menu bar integration, confirmation prompts,
revealing items and moving them to the trash remain unavailable.
Use the GUI menu and dialog widgets for in-window interactions.
Cross-window pointer tracking depends on SDL
reporting mouse focus, which a compositor can restrict during a grab.

On Linux, `gfx.begin` (including GUI frames) applies pending SDL pixel
size changes before setting up the projection. An event-driven renderer
using `std.gpu` directly can call `gpu.frame_size` before recording the
next frame. This lets a single redraw fill the resized window even when
Vulkan leaves the choice of image size to the application, as on Wayland.

## Accessibility

`gui.accessibility_snapshot` collects visible controls in declaration
order. It clips their bounds to the viewport, hides controls outside the
active modal, and reports label ranges, roles, focus, enabled and checked
state. Label ranges refer to the current frame's `ui.tree.texts`.

On macOS, `gui.wait` and `gui.pump` publish these controls as AppKit
accessibility elements. Buttons, checkboxes, radio buttons, menu items
and popups expose a press action. Custom loops can call
`win.accessibility` with a snapshot and the associated text storage.
The bridge covers a flat list of controls. It does not expose editable
document contents, text ranges, or all actions and values. Native Linux
AT-SPI and Windows UI Automation adapters remain to be implemented.

## Tests

`./test/run.sh desktop` cross-builds ten Windows applications, the
Win32 smoke program and Linux window, Relay and workspace programs for x86-64 and
AArch64. This requires no display. `gyr test std/win/tests --host native`
checks shared input logic without opening a window. Linux runtime tests
that call SDL, including the audio device test, require the SDL runtime.

Run `gyr run examples/workspace -- --headless` for a three-frame check of selection, filtering and tab movement with a test font. Use `--smoke` instead to exercise the same interactions in a real window and check for dropped events and rendering work.

For native testing use a disposable, logged-in desktop with a working
GPU. The macOS and Windows smoke programs open a window, post native
events and temporarily change clipboard contents. Avoid using them with
valued clipboard data. The Linux smoke opens a Vulkan window and checks
the bottom-right pixel of the first frame after shrinking and growing it.
It injects SDL keyboard events for a registered shortcut and an unbound
key, and verifies that the audio callback drains the mixer queue.
Linux and Windows also compare
offscreen GUI and game frames against the same expected output as macOS.
The Linux desktop comparison allows one step of rounding on the drag
ghost's blue channel and the selection overlay's red channel. It checks
all other values exactly.
Both runs include native Vulkan diagnostics, draw and render pass checks,
ordered texture uploads, shader reload and [inspector PNG export](graphics.md#inspect-a-frame). To exercise only
the offscreen GPU suite on either platform, use
`GYR_GPU_SPIRV=1 ./test/run.sh gpu` with a working Vulkan driver.

```sh
GYR_DESKTOP_SMOKE=1 ./test/run.sh desktop
```

For the results and limitations of guest runs on Apple Silicon, see the
[Fedora ARM64 report](../test/hw/gpu/linux-aarch64-fedora-parallels.report.txt)
and [Windows 11 report](../test/hw/gpu/windows-parallels.report.txt).
Both guests used software Vulkan.

On Windows use Git Bash, with symlinks enabled at checkout and a
Visual Studio build of Gyr. The test reports the Vulkan device IDs
actually selected for presentation. To require a particular GPU set
`GYR_GPU_VENDOR` to the decimal PCI vendor ID.

```sh
GYR_GPU_VENDOR=4318 GYR_DESKTOP_SMOKE=1 sh test/desktop/run.sh "$PWD/build/gyr.exe" "$PWD"
```

The **Desktop Vulkan smoke** workflow is manually dispatched. Its Linux
job runs Xvfb and a private headless Weston compositor with Mesa. For a
physical Windows run on the default branch, select `windows_hardware`.
Provision three isolated self-hosted Windows x64 runners with interactive
desktop sessions, Vulkan drivers, Git Bash, Visual Studio, Python and
symlink support. Configure the following additional labels.

| Runner label | Required Vulkan vendor |
|---|---|
| `vulkan-amd` | AMD (4098) |
| `vulkan-nvidia` | NVIDIA (4318) |
| `vulkan-intel` | Intel (32902) |

Each job fails if the selected device does not match the label. A
successful cross-build alone gives no evidence about the driver or
desktop session. If the labelled runners are unavailable, leave the
hardware option off.
