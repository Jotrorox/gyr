# Desktop accessibility

`gui.wait` and `gui.pump` publish the most recently arranged frame to
the window system. A client can inspect the resulting controls and send
actions even when the application is waiting for input.

## Using a custom loop

After layout and interaction, publish the controls and their text from
the same frame. Begin with two empty arrays.

```gyr
var items: [win.Accessible; >..] = []
var bytes: [u8; >..] = []
gui.accessibility_snapshot(&ui, &mut items)
gui.accessibility_text(&ui, &items, &mut bytes)
win.accessibility(&window, &items, &bytes)
```

Continue to feed window events into `gui.feed`. An accessibility action
arrives as `win.Event.Access` carrying the widget ID. The next interaction
pass checks the current visible tree, enabled state and action type.
Pressing a checkbox, selecting a radio button, opening a menu or changing
a slider uses the same widget state as ordinary input. A native focus
request leaves the pointer in place.

A custom renderer can supply its own `win.Accessible` records. IDs must
be nonzero and unique within the window. Put each parent before its
children. A parent of zero means the window. Frames are clipped content
pixels, with the origin at top left. The native adapters keep a copy
until the next publication or close. Each window can publish 2,048
controls and 557,056 bytes of text, matching the GUI's layout and state
limits.

## Reading the snapshot

Panels, scroll views, dialogs, tables, rows, menu bars, tab groups and
trees give controls a semantic parent. Plain layout rows and columns
pass their parent through. Children of an expanded tree branch use the
branch as their parent. A modal hides the rest of the window. Controls
that are fully clipped are omitted.

The label occupies `bytes[start..start + len]`. Those offsets also work
in `ui.tree.texts`. A text field's contents occupy
`bytes[value_start..value_start + value_len]`. The selection anchor and
caret are UTF-8 byte offsets within that value. Equal offsets indicate
an insertion point. The adapters convert positions to UTF-16 code units
on macOS and Unicode character offsets on Linux. For example, in
`A😀Z` the emoji occupies bytes 1 through 4, UTF-16 units 1 and 2, and
character index 1. Ranges end just past the last included unit.

Text fields and areas expose up to 1,024 UTF-8 bytes. Caller-owned
document editors publish their primary selection during
`gui.editor_input`. Longer documents expose a read-only excerpt of up
to 1,024 bytes around the caret. This prevents a whole-value write from
discarding the unreported part of a document. Read-only editors permit
selection.

`Select` and `Replace` address a byte range in the published value.
`win.access_replace` validates the range and UTF-8, reserves room for
the entire edit in the queue, then pushes a header followed by
`Bytes` events. The GUI reassembles them before editing and drops any
incomplete replacement. A successful edit participates in undo.
Numeric controls provide `number`, `min`, `max` and `step`. Progress
indicators report a fraction and only sliders accept `SetNumber`.

## Native adapters

- **macOS** uses AppKit accessibility elements with stable identities
  across redraws. The window reports the focused control to AppKit as
  keyboard focus moves. Text controls expose value, character count, selection,
  selected text and substring queries. Clients can set the selection,
  replace selected text or set the value. Sliders accept increment,
  decrement and value changes. The visible character range covers the
  published text. Per-character screen rectangles are unavailable.
- **Windows** responds to `WM_GETOBJECT` with a
  [UI Automation fragment provider](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-serversideprovider).
  It supports navigation, hit testing, screen bounds, focus and the
  Invoke, Toggle, Value and RangeValue patterns according to role.
  Focused controls send property changes for toggles, slider values and text.
  Text editing uses Value for the entire field. UIA TextPattern and
  its range objects are unavailable.
- **Linux** uses `libdbus-1.so.3` on both supported architectures. At
  first publication it checks `AT_SPI_BUS_ADDRESS`, or asks the session
  accessibility service for an address if accessibility is enabled.
  Enable the service before opening the application. The bridge
  [registers the application](https://gnome.pages.gitlab.gnome.org/at-spi2-core/devel-docs/doc-org.a11y.atspi.Socket.html)
  and exposes an [Accessible](https://gnome.pages.gitlab.gnome.org/at-spi2-core/devel-docs/doc-org.a11y.atspi.Accessible.html)
  tree with Component, Action, Text, EditableText and Value operations.
  D-Bus introspection lists the implemented methods on each object.
  A descriptor watcher wakes SDL on bus activity. The main thread handles
  the messages and sends focus, checked state, text, caret and value events.
  If the watcher is unavailable the pump limits waits to 20 ms.
  Screen coordinates depend on the
  compositor reporting the window origin. Window-relative bounds work
  without that origin. Programs using only queue and text helpers keep
  static linking.

## Verification

Run the headless GUI tests with `build/gyr test lib/gui --host native`.
The [accessibility cases](../lib/gui/tests/access.gyr) cover nested
parents, clipped and obscured controls, modal changes, disabled
controls, UTF-16 surrogate boundaries, multi-event text replacement,
queue exhaustion and document undo.

For a native check, run the widgets example in a logged-in desktop
session. Inspect a panel and its children with Accessibility Inspector,
Accessibility Insights for Windows or Accerciser. Focus a text field,
change its value, press a checkbox and verify the corresponding GUI
state. On macOS and Linux, select an emoji and replace just that selection.
Close the window and check that old controls can no longer be activated.

### Screen reader checks

The following checks use the widgets example. Tab through the name field,
dark checkbox, volume slider and button. Space toggles the checkbox and
Right raises the volume from 40 to 42. The scripts match English output.

- On a Mac, run `sh test/desktop/voiceover.sh build/gyr` to check AppKit
  focus and values. The test brings its own window forward and needs
  Accessibility permission. For announcements, start VoiceOver, enable
  **Allow VoiceOver to be controlled with AppleScript** in VoiceOver
  Utility's General pane and run `sh test/desktop/voiceover.sh --speech build/gyr`.
  Use a US keyboard layout. Restore the settings afterward. The script
  leaves them unchanged.
- In a disposable Windows session, build `examples/widgets` as `widgets.exe`
  and run `test\desktop\nvda.ps1 -Nvda C:\portable\nvda.exe -Widgets .\widgets.exe`
  from PowerShell. Use a portable NVDA copy with other screen readers off.
  The test checks NVDA speech output using a temporary profile and silent
  synthesizer. It stops sending keys if the example loses focus.
- On Linux, run `sh test/desktop/orca.sh build/gyr` with Orca, Xvfb,
  xauth, xdotool, D-Bus, gdbus, the AT-SPI registry, Speech Dispatcher
  and its eSpeak NG module installed. The script starts a private display
  and accessibility bus and sends audio to the ALSA null device.
