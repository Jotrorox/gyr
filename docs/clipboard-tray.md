# Clipboard, file drags and tray menus

Use `win` on the main thread with an open window. Keep polling or awaiting events while the application owns clipboard data, a drag or a tray icon. The desktop can request data after the originating call returns. These APIs copy the input, so the caller may reuse its buffers immediately. On targets without a window system, setters return `false` and reads return zero.

## Copy and paste

| Call | Result |
| --- | --- |
| `win.clipboard_set_image(png)` | Publishes a PNG byte slice. Returns `true` on success. |
| `win.clipboard_get_image(&mut out)` | Returns the PNG byte count. |
| `win.clipboard_set_files(&[a, b])` | Publishes absolute UTF-8 paths, preserving their order. Returns `true` on success. |
| `win.clipboard_get_file(index, &mut out)` | Returns the byte count of the zero-based path, without a trailing NUL. |

A setter replaces the clipboard contents. A Wayland compositor needs an input seat for clipboard ownership. A seatless headless compositor can reject a clipboard offer. To copy text, continue using `win.clipboard_set` and `win.clipboard_get`. Copying files transfers references to existing files. It does not read their contents or delete the originals.

The image and file getters copy a whole item. Zero means unavailable, missing, invalid or unreadable. When the result exceeds the buffer length, the buffer is unchanged. Use a short slice to query size, then check the return value again when reading. Another application can replace the clipboard between calls. macOS may change the Unicode normalization of a path.

```gyr
use fmt
use win

fn paste_paths() {
    var path: [u8; win.TRANSFER_PATH_MAX] = [0; win.TRANSFER_PATH_MAX]
    for i in 0..win.TRANSFER_FILES_MAX {
        let n = win.clipboard_get_file(i, &mut path)
        if n == 0 || n > path.len() { break }
        fmt.println("{}", &path[0..n])
    }
}
```

A file offer contains 1–128 paths, each up to 4096 UTF-8 bytes. Empty names, embedded NULs, malformed UTF-8 and relative paths are rejected. Use drive-qualified or UNC names on Windows. The portable `win.file_uris` and `win.file_from_uris` helpers convert between POSIX paths and `text/uri-list`. They escape delimiters and skip remote URI authorities and malformed records.

PNG is the interchange format. [lib/img](../lib/img/src/img.gyr) provides `img.encode_png` and `img.decode` for RGBA pixels. `win.clipboard_png_size` checks the signature, header and chunk boundaries through IEND, which also removes Win32 allocation padding. It does not decode pixels or verify CRCs. Treat clipboard contents as untrusted input and apply your application’s size limits before decoding.

| Platform | Image | Files |
| --- | --- | --- |
| macOS | AppKit `public.png`, with TIFF conversion on read | File URLs on `NSPasteboard` |
| Windows | Registered PNG, plus a GDI+ bitmap conversion for [native bitmap formats](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard-formats). The bitmap fallback can lose transparency. | `CF_HDROP` with UTF-16 paths |
| Linux | `image/png` via [SDL clipboard data](https://wiki.libsdl.org/SDL3/SDL_SetClipboardData) | `text/uri-list` via SDL |

## Drag files across applications

Call `win.drag_enable(&w)` once after opening a source window, before the first press. It returns whether the backend could prepare the source. When the user moves the pointer beyond your drag threshold with the left button held, call `win.drag_files(&w, &[path])` once for that gesture. The file list follows the clipboard rules. A successful return means the system started tracking the drag. The destination can still decline it and the user can cancel. All sources offer copy only. Starting a drag leaves the general clipboard unchanged.

The destination receives an existing `win.Event.DropFile(handle)` per file. Read each handle promptly with `win.drop_path(&w, handle, &mut out)` using a `win.DROP_PATH_MAX` buffer. Handles belong to a bounded ring. The incoming path limit is separate from the clipboard limit.

* macOS starts an AppKit dragging session with file URLs and Workspace icons.
* Windows uses [Shell drag and drop](https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/nf-shlobj_core-shdodragdrop) with a private file data object. Its modal loop can run until the user lets go or cancels.
* Linux applications using outgoing drags link SDL 3.2+, `libxcb.so.1` and `libwayland-client.so.0` (Wayland 1.20+). The encoded URI list is limited to 128 KiB. [Xdnd](https://wiki.freedesktop.org/Specifications/XDND/) uses a private XCB source window, waits for the destination’s response and pumps SDL events during tracking. On [Wayland](https://wayland.freedesktop.org/docs/html/apa.html), the source listens for the compositor’s button serial on the first pointer seat. It needs `wl_seat` v5 and `wl_data_device_manager` v3. This is why the window must be enabled before the gesture.

## Tray menus

Each window can own one icon. Pass packed RGBA8 pixels, with each dimension between 1 and `win.TRAY_ICON_MAX` (256). A second `tray_show` fails while that window owns an icon. `tray_hide` is idempotent and removes the entire menu. Closing the owner also releases the icon.

```gyr
use win

fn add_tray(w: &win.Window, pixels: &[u8]) -> bool {
    if !win.tray_show(w, 16, 16, pixels, "Notes") { return false }
    if win.tray_add(w, "Show notes", 1) &&
        win.tray_add(w, "", 0) &&
        win.tray_add(w, "Quit", 2) { return true }
    win.tray_hide(w)
    false
}
```

An empty label inserts a separator. Up to `win.TRAY_ITEMS_MAX` (64) entries fit, including separators. Selected items deliver `win.Event.Menu(id)` to the owning window, even while another window has focus. All `u32` IDs are usable. Share IDs with the application menu to reuse command handlers.

macOS uses a status bar item. Windows uses a notification-area icon and a popup menu. Windows limits labels to 511 UTF-8 bytes here and tooltips to 127 UTF-16 units. Linux uses SDL’s tray support, which depends on the desktop’s indicator service. If creation fails, keep the same commands accessible from the window. An active Linux tray bounds SDL waits to 50 ms so GTK actions can be serviced while the window is otherwise idle.

## Verification

Run the portable tests without a display and build the [native probe](../std/win/tests/transfer/smoke.gyr) for a desktop session.

```sh
build/gyr test std/win/tests
build/gyr test std/win/tests --host native
build/gyr run --host native std/win/tests/transfer/smoke.gyr
```

The default probe opens and closes a window, reports backend availability and checks the tray lifecycle where supported. Pass `--interactive` and an absolute file path to the executable to test dragging out, receiving drops and selecting tray actions. **Running the executable with `--clipboard` replaces the system clipboard.** Use that mode in a disposable session for a PNG and multi-file round trip.
