# Desktop backends and validation

## Create and ship an application

Use a native build of Gyr on Apple silicon, Windows x86-64 or Linux x86-64
or AArch64. With `gyr` on your path, create and run a counter.

```sh
gyr new myapp --template desktop
cd myapp
gyr run
gyr build --release --bundle
```

The generated project uses `host = "native"`, `gui.app.run` and an
`[app]` section. Set a unique identifier before distributing your build.
The [packaging guide](toolchain.md#desktop-applications) covers the macOS
app bundle, Windows GUI executable, Linux launcher, release archives,
icons, signing and optional notarization. For a cross-build, pass a host
such as `--host windows-x86_64`. A target needs its own graphics driver
and runtime libraries. macOS defaults to Metal. Windows and Linux use Vulkan.

Start with these working applications from the repository root.

| Example | What to try |
|---|---|
| [Widgets](../examples/widgets) | Explore the controls, themes and keyboard behavior. |
| [Workspace](gui-desktop.md) | Dock and detach panels, inspect a widget, use commands and reload resources. |
| [Studio](../examples/studio) | Save a scene to JSON, open it again or drop the file onto the window. |
| [Gyr Code](../examples/code/README.md) | Open a project, edit multiple documents, restore a session and recover unsaved work. |

Read [desktop services](desktop-os.md) for prompts, menus, launch
arguments, directories and single-instance messaging. [Clipboard, drag
and tray](clipboard-tray.md) describes the native data formats and
compositor requirements. [Text rendering](desktop-text.md) and
[document editing](large-documents.md) cover font fallback, mixed text
directions and the indexed editor.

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

The Linux executor waits for SDL events alongside file descriptors and
timers. The [wait integration](desktop-os.md#displays-and-preferences)
describes the fallback paths. SDL provides confirmation prompts and
file dialogs, including through the desktop portal. A logged-in session
and a working dialog provider are needed for interactive use.
Linux exports [application menus](desktop-os.md#menus) registered with
`win.menu_add` to the desktop via the AppMenu registrar on X11 and the
KWin appmenu protocol on supported Wayland compositors. If the desktop
cannot display the menu or the registrar exits, `gui.draw` shows it
inside the window.
Keyboard shortcuts and menu clicks deliver the same `Event.Menu`.
Cross-window pointer tracking depends on SDL
reporting mouse focus, which a compositor can restrict during a grab.

On Linux, `gfx.begin` (including GUI frames) applies pending SDL pixel
size changes before setting up the projection. An event-driven renderer
using `std.gpu` directly can call `gpu.frame_size` before recording the
next frame. This lets a single redraw fill the resized window even when
Vulkan leaves the choice of image size to the application, as on Wayland.

## Closing a document

A close request makes `gui.wait` return false and latches `host.quit`.
A document application should finish processing the final events and
widget changes before asking the user to save. Call
`gui.resolve_close(&mut host, approved)` and leave the loop only when it
returns true. A failed save, cancelled prompt or unavailable dialog should
leave the window open. The [Code loop](../examples/code/src/main.gyr) and
[Studio loop](../examples/studio/src/main.gyr) demonstrate both paths.

## Accessibility

`gui.wait` and `gui.pump` publish semantic controls and route actions
through AppKit, Windows UI Automation or Linux AT-SPI. The
[accessibility guide](accessibility.md) covers custom loops, editable
ranges, focus, clipping, supported patterns and backend limitations.

## Tests

`./test/run.sh desktop` cross-builds ten Windows applications, the
Win32 smoke program and Linux window, Relay and workspace programs for x86-64 and
AArch64. This requires no display. `gyr test std/win/tests --host native`
checks shared input logic without opening a window. Linux runtime tests
that call SDL, including the audio device test, require the SDL runtime.

Run `./test/run.sh gui` on each desktop system for the headless Code,
Studio and Workspace checks. Run `gyr run examples/workspace -- --smoke`
to check for dropped events and drawing work in a real window.
Use `--popout-smoke` to validate opening a second window and returning
its panel to the main window.

The offscreen GUI check compares every pixel of a 200 × 160 frame
against [widgets.png](../test/gui/expected/widgets.png). It uses the
built-in font and allows four levels per 8-bit channel for GPU rounding.
A failure reports the pixel count, maximum difference and bounding box.
The separate text golden retains the more precise geometry and pixel
assertions. To accept an intentional change on a Mac with Metal, run
`UPDATE=1 sh test/gui/run.sh "$PWD/build/gyr" "$PWD"` and inspect the
PNG and text diffs before committing them.

On Linux, `sh test/desktop/x11.sh "$PWD/build/gyr"` starts its own Xvfb
display. It types into Code, verifies a checkpoint, cancels and then
accepts a close prompt, compares saved bytes and checks clipboard data
and a file drag between two processes. It needs Xvfb, xauth, xdotool,
xwininfo, a C compiler and Xlib development files. The separate
`sh test/desktop/wayland.sh "$PWD/build/gyr"` check starts Weston.

Windows CI uses a private SwiftShader runtime for the GUI suite. To
reproduce it locally, point `GYR_GUI_SWIFTSHADER` at a directory containing
`vulkan-1.dll`, `vk_swiftshader.dll` and `vk_swiftshader_icd.json`.
The runner copies those files beside its temporary executables.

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

The **Desktop Vulkan smoke** workflow runs on relevant pull requests,
weekly and on manual dispatch. Linux runs Xvfb and a private headless
Weston compositor with Mesa.

### Physical Windows GPU validation

Physical Windows results are pending. To collect them, manually dispatch
the default branch with `windows_hardware` selected. Each isolated Windows
x64 runner needs an interactive session, Git Bash, PowerShell with CIM
access, Visual Studio, Python, symlinks enabled at checkout and a working
Vulkan 1.2 or newer driver. Assign the corresponding additional runner label.

| Runner label | PCI vendor | Vulkan driver id |
|---|---|---|
| `vulkan-amd` | AMD (4098) | 1 |
| `vulkan-nvidia` | NVIDIA (4318) | 4 |
| `vulkan-intel` | Intel (32902) | 5 |

To collect the same evidence locally, run from Git Bash with a fresh
output directory name. Set the vendor to the expected decimal PCI id.

```sh
GYR_GPU_VENDOR=4318 GYR_DESKTOP_SMOKE=1 GYR_GPU_EVIDENCE=desktop-nvidia \
  sh test/desktop/run.sh "$PWD/build/gyr.exe" "$PWD"
```

The vendor setting checks the driver's selection. It never forces a
particular device. The native window, colour glyph, game and GUI tests
each query `gpu.capabilities` on their own open device. The test requires
an integrated or discrete adapter, a matching vendor driver, a matching
healthy PCI display device from Windows and consistent Vulkan properties
across the probes. Missing reports, CPU, virtual and known software
drivers fail. These checks detect accidental fallback and mislabelled
runners. They rely on the runner and driver reporting accurate properties.

The window log records the selected present mode and successful presents
for each swapchain. Vsync must start and finish in FIFO. With vsync off
the test expects MAILBOX when available, otherwise IMMEDIATE, otherwise
FIFO. Both changes must recreate the swapchain and present successfully.
A CPU renderer can be slower than the display refresh rate even with
vsync off, so its FPS figures are diagnostic. Other device classes keep
the display pacing checks when the initial rate is at most 240 FPS.

Download the per-run `windows-vulkan-*` artifact within 30 days. It
contains the commit and vendor, Windows and Vulkan driver versions,
native window and input results, the swapchain readback in `window.ppm`,
`colour.png`, `gui.png`, screenshot differences and game pixel samples.
Images come directly from the tested buffers. The job preserves partial
evidence on failure. Only a completed suite writes `result=passed` to
`manifest.txt`.

Leave both GPU variables unset for software smoke. To exercise rejection
without a physical runner, run `sh test/desktop/check-physical.sh` on any
desktop host. To replay a guest run, capture the Windows probe's stdout
with `window.exe smoke > guest-window.log` in Command Prompt, then run
`sh test/desktop/check-physical.sh guest-window.log` on the host. The
replay checks for a CPU or virtual report before testing all three labels.
