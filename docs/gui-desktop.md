# Desktop GUI applications

Start with [the workspace](../examples/workspace/src/main.gyr) for menus, docking, a second window and file watching. Run it from the repository root with `gyr run examples/workspace`. Use the **Workspace** menu, right-click, or press Cmd+P on macOS or Ctrl+P on Windows and Linux.

## A small application

With `gui = { lib = "gui" }` under `[deps]` in `gyr.toml`, the following program opens a window and counts clicks.

```gyr
use gui
use gui.app

struct Counter {
    button: u32,
    count: u32,
}

pub fn declare(m: &mut Counter, ui: &mut gui.Ui) {
    gui.labelf(ui, "Count {}", m.count)
    m.button = gui.button(ui, "Add one")
}

pub fn update(m: &mut Counter, ui: &gui.Ui) -> bool {
    if !gui.clicked(ui, m.button) { return false }
    m.count += 1
    true
}

async fn main() -> u8 {
    var m = Counter { button: 0, count: 0 }
    await app.run("Counter", 320, 200, &mut m)
}
```

The two public methods satisfy `app.Model`. Declare controls in `declare`. Read their answers in `update` and return true when the model needs another frame. Bound controls like `gui.checkbox_bind` copy an edit back when declared in the following frame. The loop handles fonts, display scale, system appearance, presentation and cleanup.

For multiple windows or asynchronous work, drive `gui.wait` and `draw.begin_fonts` directly. Keep each window's `gui.Ui`, `gui.Host` and renderer separate. Each UI has sizable fixed tables. The [window example](../examples/workspace/src/windows.gyr) initializes each part separately to keep stack use down.

## Save and rearrange a workspace

Begin with `dock.ROOT`, which has a single pane numbered 0. Give each panel a stable, nonzero id. Its title comes from `titles[id - 1]`. A split replaces one existing leaf with two panes, so repeated splits support nested rows and columns. The fraction specifies the share kept by the original pane.

```gyr
var tree = dock.ROOT
assert(dock.split(&mut tree, 0, 1, layout.Dir.Row, 0.6))
assert(dock.add(&mut tree.tabs, 1, 0))
assert(dock.add(&mut tree.tabs, 2, 1))
let titles: [&[u8]; 2] = ["Scene", "Inspector"]
```

During declaration, iterate to the end and close every pane. `dock.next_pane` opens and closes the surrounding splits and floating frames.

```gyr
var panes = dock.walk(&mut tree)
while let Some((_, tab)) = dock.next_pane(ui, &mut tree, &mut panes, &titles) {
    gui.push_id(ui, tab)
    match tab {
        1 => gui.label(ui, "Scene contents"),
        2 => gui.label(ui, "Properties"),
        _ => gui.label(ui, "Drop a tab here"),
    }
    gui.pop_id(ui)
    gui.end(ui)
}
```

After interaction, call `dock.update(&mut tree, ui)`. Request a redraw when it returns true. The tree holds up to eight panes and 32 panels.

- `dock.split_panel` moves one of several tabs into a new pane.
- `dock.detach` floats a tab in the current window. Drag **Move** or **Size** to adjust the panel. **Dock** returns it to its original pane. Geometry uses logical points and is clamped to the viewport when displayed.
- `dock.transfer` moves an id between two workspaces. For a cross-window drag, call `dock.release` before interaction and pass its result to `dock.accept`. The workspace example opens a native window for the Guide. Closing the window returns that panel to the main tree.
- `dock.save` atomically publishes versioned JSON. Call `dock.load` after adding the expected panels. Loading checks split order, panes, panel membership, active tabs and geometry before replacing the tree. `dock.encode` and `dock.restore` work in memory. The file stores one tree, including floating panels. The example disables saving while the Guide belongs to another window.

## One set of commands

Declare an array of `desktop.Action` containing a label, shortcut hint, `desktop.Command` and enabled state. Use stable nonzero command ids. `desktop.shortcut` creates an application command. Set its `scope` to a widget id for a shortcut that requires focus. Use `cmd: true` for standard shortcuts and `Cmd+` in menu hints. The input and menu layers handle the Ctrl equivalent.

1. Reset `desktop.BINDINGS` each frame. Call `desktop.menu_items` inside a menu or context menu. Use `desktop.bind` for standalone buttons.
2. Keep a `desktop.PICKER` in the model. Call `desktop.show_picker` to open it and `desktop.palette` each frame. Arrow keys move the selection, Return chooses it, and Escape cancels. Filtering ignores ASCII case and matches other UTF-8 bytes exactly.
3. Before interaction, call `desktop.accelerators` with the same actions. It consumes a matching native menu event or keyboard shortcut. Focused shortcuts take priority over global shortcuts. Global shortcuts are suppressed in modals. For a native menu, register global actions once with `desktop.application_menu` after opening the window.
4. After interaction, read `desktop.activated` and `desktop.picked`. Send the returned id and accelerator results to the same handler. [The workspace](../examples/workspace/src/main.gyr) illustrates this in `declare`, `after` and `action`.

The accelerator table holds 128 commands and the bindings table holds 256 widget-to-command pairs. Check `bindings.dropped` to detect capacity errors. Disabled actions are excluded from palette results and dispatch.

## Controls and appearance

| Declare | Read or update |
| --- | --- |
| `desktop.numeric` | Pass the returned handles to `desktop.numeric_update` with the value. Direct edits keep the last valid value. Return commits and the steppers clamp to the range. |
| `desktop.searchable` | `desktop.picked` returns the original option index, even after filtering. Each picker needs a separate owner id and state. |
| `desktop.date_picker` | Initialize a `desktop.calendar` with a valid date. `desktop.date_update` changes the selected date only when a day is chosen. |
| `desktop.rgba` | Binds an HSV picker and opacity slider to a `theme.Color`. |
| `desktop.notice` | Keep `desktop.SILENT` in the model. Post with `desktop.notify` and process dismissal with `desktop.notice_update`. A duration of zero leaves the notice up until dismissed. |

`app.sync_appearance` reads system dark mode, high contrast and reduced motion. The compact app loop calls it on startup and on appearance changes. Custom palettes retain their colours. `gui.reduce_motion` stops scroll coasting and snaps control transitions while keeping the application clock running.

`gui.set_appearance` accepts a widget kind, an id and an override based on `gui.DEFAULT_APPEARANCE`. Use id 0 for all widgets of the kind. Per-id properties take priority. Colours can use roles such as `gui.Tone.Accent`, `Success`, `Warning`, `Danger` or a custom `RGB` value. Radius and border width are in points. There is room for 64 distinct rules per UI. Reusing the same kind and id replaces a rule. `gui.reset_appearance` clears the table.

## Reload files while the app runs

Pass an existing directory you control to `gyr run examples/workspace -- --live DIR`. The app watches the directory and individual files so both atomic replacements and in-place edits work. It sleeps between window and file events. Missing files are optional. An invalid edit keeps the last valid resource.

| File | How to use it |
| --- | --- |
| `layout.json` | Choose **Save layout** or Cmd/Ctrl+S to create or replace it. The app reloads changes and restores the layout next time it runs with the same directory. |
| `theme.json` | Supply a JSON object such as `{"light":true,"accent":2714737,"gap":6,"radius":4}`. Omitted fields use the built-in palette. |
| `guide.md` | Replace the Guide with UTF-8 Markdown using the subset in `gui.rich`. |
| `gfx.ui.gsh` | Publish a checked shader with `gyr check --emit-shaders DIR examples/workspace` after editing the UI shader. Use the same compiler, host and shader backend as the running application. Only use trusted build outputs. |

Theme keys include `light`, the 24-bit decimal RGB colours `accent`, `focus`, `background`, `text`, `control`, and the point sizes `radius`, `gap`, `padding`, `font_size` and `row_height`. The first three sizes accept 0 through 128, the font accepts 6 through 96, and row height runs from the font size to 256. Apply the unscaled base with `live.apply` on each frame to follow DPI changes.

`gui.live` caches up to 8192 bytes per asset. Its readers return `Some(true)` for a replacement, `Some(false)` for identical content, and `None` if reading or validation failed. A notification for an unrelated file therefore leaves unsaved layout changes alone. The shader uses `gfx.reload_ui` separately between frames. It observes the [shader reload rules](graphics.md) and has no 8192-byte asset limit.

## Inspect and test

In the workspace, Cmd/Ctrl+I toggles the inspector with a history of the latest six relevant events. Shift+F12 pins or unpins the box under the pointer. The log stores event classes and widget ids only. Enable it independently with `gui.set_trace` and select a widget with `gui.pin_inspector`. The inspector key defaults to F12 in debug builds and can be set with `gui.set_inspector_key`.

`gui.test.script` executes a sequence of `test.Step` actions and assertions on an arranged frame. It returns the first failing zero-based index or `None` on success. Rebuild the frame between scripts when the model changes the visible controls. `test.diff_rgba` compares tightly packed RGBA8 images with per-channel tolerance and returns a failing pixel count, bounding box and maximum channel difference.

Run these checks from the repository root.

```sh
build/gyr test lib/gui/tests
build/gyr run examples/workspace -- --headless
build/gyr run examples/workspace -- --smoke
build/gyr run examples/workspace -- --popout-smoke
examples/workspace/test-live.sh
```

The last three checks need a display and GPU. The live test uses a temporary directory, builds a compatible modified shader, verifies replacement and unchanged-file handling, and edits the theme and Guide while the window is open.
