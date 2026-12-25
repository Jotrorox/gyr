# Desktop services

Use `win` on the main thread for window and desktop integration. The
[desktop backend guide](desktop.md) covers installation and smoke tests.
Use `os.path` and `os.instance` independently of the windowing libraries.

## Prompts and files

Use `win.ask` for operations that can lose work. Only an explicit choice
of the second action returns `Secondary`.

```gyr
match win.ask("Recovery", "Open the saved edits?", "Recover", "Discard") {
    win.Answer.Primary => restore_edits(),
    win.Answer.Secondary => discard_edits(),
    win.Answer.Cancelled | win.Answer.Unavailable => {}
}
```

`win.confirm(title, message, ok, cancel)` returns true only for the
primary action. The backends use an AppKit alert, a Win32 message box
or an SDL message box. A dismissed prompt and failure to display it
both leave pending edits alone in the example.

`win.open_file_dialog(title, out)`, `win.open_dir_dialog(title, out)`
and `win.save_file_dialog(title, default_name, out)` copy one UTF-8 path.
`win.open_file_dialog_in(title, initial_dir, extension, out)` accepts
one extension without a leading dot, such as `"png"`. An empty folder
or extension keeps the system default. Zero means no complete path was
obtained, including cancellation, an unavailable provider or too small
a destination. A 4096-byte buffer covers Gyr's Linux dialog limit.

On Linux, SDL 3.2 selects the available file dialog provider, such as
the desktop portal. A portal requires a session bus and a backend for
the running desktop. These calls are modal. While SDL completes the
request, Gyr continues to pump native events into the window queues.

| Operation | macOS | Windows | Linux |
| --- | --- | --- | --- |
| `win.open_file(path)`, `win.open_url(url)` | NSWorkspace | ShellExecuteW | SDL_OpenURL |
| `win.reveal(path)` | Finder selection | Explorer selection | FileManager1 via `dbus-send`, falling back to the parent folder |
| `win.trash(path)` | NSFileManager | Recycle Bin through the shell | `gio trash` |
| `win.notify(title, body)` | NSUserNotificationCenter for an app bundle | Notification area balloon for an open window | `notify-send` |

These functions return whether the request succeeded. Notifications may
be suppressed by OS permissions, focus modes or daemon policy. Linux
helper programs are optional and launched with separate arguments. The
trash helper has no permanent-delete fallback. Check the return value.
Only open files and URL schemes your application intends to support.

## Menus

Register application commands once with
`win.menu_add(group, title, key, mods, command)` and
`win.menu_add_separator(group)`. An empty key makes a command available
through its menu alone. Listen for `win.Event.Menu(command)`.

macOS and Windows own their menu bars. On Linux, each window exports
its menu to the session bus using `com.canonical.dbusmenu`. The desktop
must have an active AppMenu registrar. On X11, the window switches to the
desktop bar after [the registrar](https://github.com/KDE/plasma-workspace/blob/master/appmenu/com.canonical.AppMenu.Registrar.xml)
accepts its XID. On Wayland, a compositor supporting the
[KWin appmenu protocol](https://github.com/KDE/plasma-wayland-protocols/blob/master/src/protocols/appmenu.xml)
receives the bus name and object path for the SDL window's surface.
Commands from the shell go to the corresponding window. Adding menu
entries updates the exported layout.

When the shell does not own the bar, `gui.draw.begin` and
`gui.draw.begin_fonts` add a bar above the application's content. This
also covers registration failure and the loss of the registrar. A new
registrar triggers registration again. `gui.wait` and `gui.pump` track
ownership and deliver each activation through `gui.event`. Linux shortcuts
accept a printable ASCII key with Ctrl or Alt and optional Shift. Command
maps to Ctrl. The first accepted binding for a key combination wins.
Holding that key down does not repeat the command.

A program using `gui.frame` directly on Linux can call
`gui.application_menu(ui, win.menu_native(w))` before its other widgets,
then read `gui.application_menu_event(ui)` once after interaction. Other
Linux renderers can use `win.menu_groups()`, `menu_group(i)`,
`menu_entries()` and `menu_entry(i)` to draw their own fallback when
`win.menu_native(w)` is false. The Linux registry holds 32 groups of up
to 64 bytes each and 512 rows including separators. Row labels can contain
up to 192 UTF-8 bytes. Check `win.dropped_menu_entries()` for rejected
registrations.

Run `test/desktop/global-menu.sh build/gyr` on Linux to test the X11
registration lifecycle against a private D-Bus registrar. It uses
`dbus-run-session`, Python with Gio, and either the current X11 display or
`xvfb-run`. Set `PYTHON` to select the interpreter. Add
`--wayland` before `build/gyr` to exercise the KWin protocol on a private
headless Weston display. This test compiles a compositor module with
`pkg-config`, the installed Weston's matching libweston headers and
Wayland server headers. It checks the address received for the actual
surface, command delivery and explicit release. It does not exercise the
Plasma panel itself.

## Displays and preferences

```gyr
var displays: [win.Monitor; 16] = [win.EMPTY_MONITOR; 16]
let n = win.monitors(&mut displays)
for i in 0..n {
    let area = displays[i]
    if area.primary {
        let _ = win.set_position(&w, area.x, area.y)
    }
}
```

`win.position(&w)` returns the outer window's top left if available.
`Monitor` gives usable desktop bounds, a primary flag and content scale.
Bounds and positions use AppKit points on macOS, physical pixels on
Windows and SDL window coordinates on Linux. Coordinates can be negative.
Some compositors, particularly Wayland, control placement and can ignore
requests. Use `win.set_maximized(&w, enabled)` and `win.is_maximized(&w)`
for maximize or restore. AppKit uses its standard zoom behavior.

To save window geometry, keep `var bounds = win.placement(1000, 720)`.
On startup, read `win.load_placement(path)` and, on success, pass the
returned bounds to `win.restore_placement(&w, &mut bounds)`. Capture the
window with `win.capture_placement(&w, &mut bounds)` after input and
before closing. Call `win.save_placement(path, &bounds)` to atomically
replace the JSON file. The normal size survives maximization. Restoration
checks the current work areas and fits the window on the primary display
when its previous monitor is missing. Wayland may ignore positioning.

Read `win.is_dark_mode()`, `win.reduce_motion()` and
`win.high_contrast()` initially and again on `Event.AppearanceChanged`.
AppKit observes appearance and accessibility display changes. Windows
uses theme and system settings messages. Linux uses SDL's theme event
and checks previously queried GNOME animation and high contrast settings
again when focus returns. Missing `gsettings` or unavailable schemas
yield false for these preferences.

`await win.next(&mut w)` on Linux parks the task until SDL has an event.
A timer still wakes at its deadline. Concurrent descriptor waits use an
SDL helper thread that monitors the executor's epoll or io_uring fd.
When active, the menu exporter and AT-SPI bridge independently watch
their D-Bus descriptors and wake SDL on incoming messages. The main
thread owns dispatch and completion processing. Cancelling a
`select` arm removes its registration. Signal handling, services that
require periodic dispatch and failure to allocate a helper may bound
the wait. Programs without `win` retain the ordinary OS wait.

## File associations and URL activations

Declare `extensions` and `schemes` in the
[application manifest](toolchain.md#desktop-applications).
LaunchServices on macOS can send one or more activations before the
first window opens or while the app runs. For programs accepting
positional files and URLs, call `win.launch_args(&w)` once after opening
a window. It skips flag-like arguments up to `--`. Applications with
options taking values can parse arguments themselves and call
`win.post_launch(&w, name)` for each activation.

On `Event.Launch`, drain the shared queue with
`win.next_launch(&mut buf)`. A result of `Some((n, url))` describes a path
or, when `url` is true, a URL. An undersized buffer stays unchanged and
the item remains queued. Use `win.LAUNCH_BYTES_MAX` (4096) for the buffer.
The queue holds 32 entries. `win.dropped_launches()` counts rejected
items. These functions deliver data without opening files or URLs.

## User directories and a single running instance

Each directory helper appends an absolute path for one application name
and returns `Some(bytes_appended)`. Invalid names or missing base paths
return `None` without appending anything. Supply one path component, for
example `org.example.Notes`. The helpers leave directory creation to
the application.

| Helper | Linux | macOS under `~/Library` | Windows |
| --- | --- | --- | --- |
| `path.config_dir` | `XDG_CONFIG_HOME` or `~/.config` | Preferences | APPDATA |
| `path.data_dir` | `XDG_DATA_HOME` or `~/.local/share` | Application Support | LOCALAPPDATA |
| `path.cache_dir` | `XDG_CACHE_HOME` or `~/.cache` | Caches | LOCALAPPDATA with `Cache` below the app folder |

Relative XDG values are ignored. Windows falls back to the profile's
AppData directories. Use a private, local, per-user folder for
`os.instance`. The following example forwards a path to the owner.

```gyr
var folder: [u8; >..] = []
let _ = path.data_dir(&mut folder, "org.example.Notes").unwrap()
match instance.acquire(&folder).unwrap() {
    Some(owner) => {
        var buf: [u8; instance.MESSAGE_MAX] = [0; instance.MESSAGE_MAX]
        let n = (await instance.next(&owner, &mut buf)).unwrap()
        let _ = win.post_launch(&w, &buf[0..n])
        instance.close(owner).unwrap()
    }
    None => instance.send(&folder, name).unwrap(),
}
```

`acquire` creates the directory and tries an exclusive file lock. The
primary owns the lock until `instance.close` or process exit. Leave the
lock files in place. `send` appends a binary message to a durable FIFO
under a separate lock, replacing its file atomically. Messages can
outlive the primary. Do not send secrets. A message holds up to 4096
bytes and the queue holds 65536 bytes including four bytes per message.

Use `instance.receive(&owner, &mut buf)` to check immediately. It returns
`Ok(None)` when empty. Use `await instance.next(&owner, &mut buf)` in
a `select` with the window to wait for the next message. This uses
`os.watch`, whose directory path must be shorter than 512 bytes. Both
operations return the required length without consuming an oversized
message. A full inbox, missing watch capability or file failure is an
error the application can report.

The [two-process test](../test/desktop/services.gyr) exercises cancellation,
delivery, a short buffer and the next owner's pending messages. The
[window test](../test/desktop/window.gyr) exercises activation, placement
and preference queries. The [Linux test](../test/desktop/linux/src/main.gyr)
also checks menu clicks, event dispatch, descriptor readiness and timers.
