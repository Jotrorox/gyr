# iPhone apps and native iOS libraries

Gyr emits ARM64 machine code directly. You can produce a Mach-O object or a
static archive on any build host. On a Mac, Gyr can also build a UIKit app,
run it on a paired iPhone or in Simulator and package a device build as an IPA.

## Run the starter

Install Xcode with the iOS SDK and an iOS Simulator runtime. The simulator
target requires an Apple silicon Mac. Check the selected Xcode installation
and available iPhones with the following commands.

```sh
xcodebuild -version
xcrun --sdk iphoneos --show-sdk-path
xcrun --sdk iphonesimulator --show-sdk-path
xcrun simctl list devices available
```

If the list has no iPhones, install the iOS runtime in Xcode's Components
settings and create an iPhone in Devices and Simulators. Set `DEVELOPER_DIR`
to select a particular Xcode installation for a shell.

```sh
gyr new myapp --template mobile
gyr run myapp --target ios-sim-aarch64
```

The starter draws a planet with a Gyr shader. Tap or drag to move the sun.
The template selects `ios-sim-aarch64`, so subsequent runs can use
`gyr run myapp` or `gyr run` from the project directory.
`gyr new myapp --target ios-aarch64` selects the same starter with a device
default. Both targets accept `--host` as well as `--target`.

For a widget app or a 2D game, choose one of the following projects.

```sh
gyr new checklist --template mobile-gui
gyr run checklist

gyr new rally --template game2d --target ios-sim-aarch64
gyr run rally
```

The checklist lets you type a new item, check off rows and swipe the list.
In Rally, drag to move the paddle, pinch to resize it and hold to restart.
Each successful return plays a short note panned to the ball's position.
On a supported iPhone both starters also provide [haptic feedback](#haptic-feedback).
`mobile-gui` defaults to Simulator. For `game2d`, specify an iOS target to
select the touch game. Both accept `--target ios-aarch64` for a device.

The same projects also run on [Android](android.md). Follow the
[shared mobile guide](mobile.md) to switch targets, package both apps
and select architecture-specific native libraries.

For Simulator, the driver prefers an already booted compatible iPhone, then a newer runtime.
It waits for the device to boot, installs the app, launches it and prints
the process ID. It opens the selected iPhone in [Device Hub](https://developer.apple.com/documentation/xcode/managing-your-simulated-and-physical-devices-in-device-hub)
on Xcode 27 or in Simulator on older versions of Xcode.
Another run replaces the running instance of the
same bundle ID. Arguments after `--` are available through `os.env`. For
example, run `gyr run -- "two words"` in the project directory.

| Variable | Effect |
|---|---|
| `GYR_IOS_SIMULATOR` | Select a specific available iPhone by its UDID from `xcrun simctl list devices`. |
| `GYR_IOS_HEADLESS=1` | Skip opening Device Hub or Simulator. The app still runs on the simulated iPhone. |

## Configure the app

Edit the generated `gyr.toml`. Choose a unique bundle identifier before
signing or installing alongside other apps.

```toml
[target]
host = "ios-sim-aarch64"

[app]
name = "MyApp"
identifier = "de.jotrorox.myapp"
version = "1.0.0"

[ios]
minimum_version = "17.0"
orientations = ["portrait", "landscape-left", "landscape-right"]
```

- `name` and `identifier` are required for an app. The version defaults to
  `1.0.0`. It sets both the short version and build number.
- `minimum_version` defaults to `17.0`. The bridge requires iOS 14 or newer.
  A quoted version has one to three decimal components. Gyr records it in
  the object's `LC_BUILD_VERSION` and passes it to Xcode for the app. Use a
  deployment version supported by your installed SDK and runtime.
- `orientations` defaults to `["portrait"]`. List each of `portrait`,
  `portrait-upside-down`, `landscape-left` and `landscape-right` at most
  once. Gyr preserves the order in `UISupportedInterfaceOrientations`.
- Optional `[app] icon = "icon.png"` names a 1024 × 1024, 8-bit RGB or RGBA
  PNG up to 8 MiB. Prefer an opaque picture. Xcode compiles the iPhone icon
  sizes. Without an icon, Simulator uses its default placeholder.
- Optional `[app] schemes = ["myapp"]` and `extensions = ["note"]` register
  URL and document types. Read the next launch item with `win.next_launch`
  on `Event.Launch`. Files open as copies.
- For [microphone input](#microphone-input), put a purpose string in
  `[ios] microphone_usage`. Leave it out for playback-only apps.
- To read the [accelerometer or gyroscope](#device-information-and-motion),
  explain the feature in `[ios] motion_usage`. Other device services work
  without this setting.
- Files in `assets/` are copied under the same name in the bundle. Keep
  regular files and directories there. Symlinks and output paths nested in
  the asset tree are rejected.

## Run on an iPhone

Pair the iPhone with Xcode, enable Developer Mode on the phone and unlock it.
Use an installed Apple Development certificate and a provisioning profile
that covers the phone and the project's bundle identifier. Find the device
identifier and the project's absolute directory with these commands.

```sh
xcrun devicectl list devices
(cd myapp && pwd -P)
```

Keep signing choices outside the source tree. On this Mac, create
`~/.config/gyr/ios.json` (or `$XDG_CONFIG_HOME/gyr/ios.json` if that variable
is an absolute path). Replace the placeholders below. Use a separate entry
for each project directory.

```json
{
  "/absolute/path/to/myapp": {
    "team": "<Apple team ID>",
    "device": "<physical iPhone UDID>"
  }
}
```

```sh
gyr run myapp --target ios-aarch64 --release
```

Gyr signs the app, verifies it, installs it with `xcrun devicectl` and
launches it on the selected iPhone. A new run replaces the running instance
of that app. Pass app arguments after `--`. Running on a phone requires
both a team and a device. Gyr never picks an attached phone automatically.

The key is the directory containing `gyr.toml`, with symlinks resolved.
If you move a project, update its key. A copy in another directory gets
no signing settings, even if it uses the same bundle identifier. The team
also applies to device builds and IPAs. Add `profile` and optionally
`identity` to the same entry for manual signing. Simulator builds and
`build --lib` ignore these settings.

## Build and sign

```sh
gyr build myapp --target ios-sim-aarch64 --bundle -o Simulator.app
gyr build myapp --target ios-aarch64 --release --bundle
gyr package myapp --target ios-aarch64
```

An iOS build produces a flat `NAME.app` in the current directory. The name
comes from `[app]`. Use `-o` for another destination. `gyr package` defaults
to the device target and the release profile. It builds a fresh app and
archives only `Payload/Gyr.app/` as `NAME.ipa`. Pick a new output path if
the previous bundle or IPA still exists.

Simulator builds use an ad hoc signature. **Device builds and IPAs are
unsigned by default.** They can be inspected or signed separately. An
iPhone needs a valid signature and provisioning profile before installation.

For local signing, configure the matching team, certificate and provisioning
profile in Xcode. Use the [project settings](#run-on-an-iphone) or select
the team for a single command.

```sh
GYR_IOS_TEAM="$TEAM_ID" gyr package myapp -o MyApp-signed.ipa
```

With a team alone, Xcode uses automatic signing with the installed signing
assets. To select a specific installed profile, use manual signing.

```sh
GYR_IOS_TEAM="$TEAM_ID" \
GYR_IOS_PROFILE="MyApp Development" \
GYR_IOS_SIGN_IDENTITY="Apple Development" \
gyr build myapp --target ios-aarch64 --release --bundle -o Signed.app
```

Setting any of these three signing variables replaces the project's signing
choices as a group. `GYR_IOS_DEVICE` overrides just the deployment device.
The identity defaults to `Apple Development` in manual mode. Signing errors
fail the command. Gyr checks for an embedded profile and runs
`codesign --verify --strict` on signed products. It does not register
devices, request new profiles, upload to App Store Connect or submit an
app for review. The signing identity and profile determine where a signed
IPA can be installed. See [Apple's provisioning profile guide](https://developer.apple.com/documentation/technotes/tn3125-inside-code-signing-provisioning-profiles).

Keep signed app bundles and IPAs out of source control. The embedded
development profile can include your team and device identifiers.
`gyr run` removes its staged bundle after installation.

The driver creates a private temporary Xcode project containing the
generated object, the native sources in `std/hal/ios`, the plist and
resources. Xcode compiles the Objective-C bridge, links the selected SDK
and performs signing. The temporary project is removed after the command.
`gyr check`, `gyr ir --verify`, `gyr size` and `gyr build --asm` work
without Xcode. Size reports describe Gyr's object before the final link.

## Use Gyr from an existing Xcode project

A library only needs C exports. For example, save this as `score.gyr`.

```gyr
pub extern "C" fn add_points(score: u32, points: u32) -> u32 {
    score +% points
}
```

Build one archive per platform in separate directories.

```sh
mkdir -p device simulator
gyr build --lib --release --target ios-aarch64 score.gyr -o device/libscore.a
gyr build --lib --release --target ios-sim-aarch64 score.gyr -o simulator/libscore.a
```

Each directory contains `libscore.a` and `score.h`. Include the header and
call `add_points(40, 2)` from C or Objective-C. Link the matching archive in
your app, along with any frameworks its imports use. To get a single
relocatable object, use `-o score.o`. An `[ios]` table also sets the deployment
version for a library. No `[app]` table is needed.

To distribute the pair as a single Xcode dependency, put each header
in its own include directory and create an XCFramework. Xcode selects
the matching archive for each destination.

```sh
mkdir -p device/include simulator/include
cp device/score.h device/include/
cp simulator/score.h simulator/include/
xcodebuild -create-xcframework \
  -library device/libscore.a -headers device/include \
  -library simulator/libscore.a -headers simulator/include \
  -output Score.xcframework
```

For imports, `gyr cparse`, `gyr bindgen` and `use c.NAME` select the
`darwin-aarch64` C ABI. Plain `char` is signed and `long double` has the
same representation as `double`. Headers can test
`__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__` (for example, `170401`
for iOS 17.4.1) and `__APPLE_EMBEDDED_SIMULATOR__` (defined only on the
simulator). Use `[c.ios]` to select shared libraries for both iOS targets.

Both objects use the Darwin ARM64 ABI. They differ in Mach-O platform,
so an arm64 simulator archive cannot substitute for a device archive.
Use `xcrun otool -lv simulator/libscore.a` to inspect the load command,
or `xcrun vtool -show-build` on an object. The [Mach-O platform values](https://raw.githubusercontent.com/apple-oss-distributions/xnu/main/EXTERNAL_HEADERS/mach-o/loader.h)
are 1 for macOS, 2 for iOS, and 7 for iOS Simulator. Gyr reserves x18 and calls
libSystem through external symbols. The compiler emits indexed BSD
archives directly. See [Apple's ARM64 calling convention](https://developer.apple.com/documentation/xcode/writing-arm64-code-for-apple-platforms).

If an embedded archive uses `audio.open` or `record.open`, include
[`audio.m`](../std/hal/ios/audio.m) and [`bridge.h`](../std/hal/ios/bridge.h)
in your Xcode target. Enable ARC, define `GYR_AUDIO=1` and link AudioToolbox
and AVFAudio. Call `gyr_ios_audio_active(true)` on scene activation and
`gyr_ios_audio_active(false)` when the scene resigns active. Open and
close devices on the main thread. To enable recording, also define
`GYR_MICROPHONE=1` and supply `NSMicrophoneUsageDescription` in your
target's Info.plist. Gyr-built apps handle this setup automatically.

## Link native code into a Gyr app

Put precompiled objects and archives in the app project. List the files
relative to `gyr.toml`. Each must match the selected platform and architecture.
Gyr records their hashes in `gyr.lock` and passes the files to the Apple linker.

```toml
[c]
objects = ["native/bridge.o"]
archives = ["native/libscore.a"]

[c.ios]
shared = ["CoreText", "/System/Library/Frameworks/CoreMedia.framework/CoreMedia", "/usr/lib/libsqlite3.dylib"]
```

Declare native functions in Gyr with `extern "C"`. A native object can
call back into a Gyr `pub extern "C"` function even when no Gyr code calls it.
Both iOS targets recognize the short names in
[`hal.host.darwin.ios.LIBS`](../std/hal/host/darwin/ios/libs.gyr). For other
SDK frameworks or system libraries, use their full install names as above.
Xcode resolves them in the selected SDK. For custom entitlements or a
different distribution workflow, link the Gyr archive in your own Xcode project.

## Write a UIKit-driven app

Use `async fn main()` for a Gyr application. UIKit owns the main thread.
Each active display tick polls kqueue without waiting, advances timers
and polls each ready task once. `await dev.present()` yields to UIKit
even if Metal is already done. `await win.next(&mut w)` suspends the task
until an input or window event wakes it. A long synchronous loop would
block input and display updates. Returning from main finishes Gyr work
and leaves the app under UIKit's control. The bundled executable requests
an 8 MiB main thread stack for Gyr and native calls.

For a synchronous entry point, export `pub extern "C" fn gyr_frame() {}`
instead of defining `main`. UIKit calls it once per active display tick.
Keep state in statics and return promptly. If you embed a Gyr library in
your own app, your native code owns startup and calls its exports.

- `win.open` attaches to one iPhone scene. UIKit chooses the dimensions.
  `win.size`, `win.safe_area` and pointer positions use drawable pixels.
  `win.scale` gives pixels per point. Handle `Event.Resize` after rotation or
  a change of safe area.
- The first touch produces left-button `MouseDown`, `MouseMove` and
  `MouseUp`. Cancellation releases outside the content with zero clicks.
  `win.touches(&w, &mut contacts)` copies up to 16 active contacts with
  stable IDs for the lifetime of each contact. For multitouch gestures,
  read the contacts each frame. Moving a secondary finger alone does
  not wake `win.next`.
- Use `win.set_keyboard(&w, true)` to request text input. Read UTF-8
  `Event.Text` and key events. Pass `false` to dismiss the keyboard.
  While editing, the bottom safe inset includes a docked keyboard.
  `win.set_status_bar(&w, true)` selects light status bar text.
- The display link pauses when the scene becomes inactive. On return,
  the event queue reports focus loss and regain. Elapsed timers resume
  on the next active frame. Persist important state as it changes.
  Desktop menus, dialogs and window management are unavailable.
- The Metal backend uses the scene's `CAMetalLayer`. The template shows how
  to load a Gyr shader, update a uniform, draw and present. Use
  `gpu.open_compute()` for offscreen work. The `gfx` library can draw text
  with Core Text system fonts. The `gui` and `game` libraries share this
  renderer. Use the [audio library](#audio-playback) for sound effects,
  streamed music and recording.
- Use `os.file.read_asset` to read the same assets on Android and iOS.
  Use `mobile.save_state` and `mobile.saved_state` for a small scene
  restoration snapshot. See [shared state](mobile.md#share-the-app).
- The bundle is read-only. Read resources with `os.path.asset` and write
  under the sandbox paths obtained through `os.path.home_dir` and
  `os.path.temp_dir`. Gyr starts the app in its bundle resource directory.
  File and socket operations use Darwin services, subject to iOS permissions.
  `os.roots.system_roots` requires `SSL_CERT_FILE` pointing to a readable
  PEM bundle. Both targets are tier 2. Child processes and Gyr `#[thread]`
  workers are unavailable.

## Widgets and touch input

Use `gui.app.run` for a model with `declare` and `update` methods. An
existing project can add `gui = { lib = "gui" }` under `[deps]`.
The built-in themes use 44-point rows and 17-point text on iOS.
`gui.wait` and `gui.pump` update `ui.safe`, request the keyboard for
focused editable fields and refresh `ui.gestures`. Return dismisses a
single-line field. The root layout, popups and modals use the safe area,
including after a rotation or a keyboard change.

Call `gui.content_size(ui)` during declaration to get the usable width
and height in pixels. Divide by `ui.tree.scale` to choose a layout in
points. Widget rectangles and touches remain in window pixels. A drag
inside `gui.scroll` moves the content and cancels the pressed row.
Reduce Motion disables the glide after release.

## Games and overlays

Add `game = { lib = "game" }` under `[deps]` for a [game loop](game.md).
`game.begin` polls contacts and skips time spent suspended on return
to the foreground. Draw to the full window and use `game.safe_area(&g)`
to position controls. `game.scale(&g)` gives pixels per point.

- `game.touches(&g, &mut fingers)` copies active `win.Touch` values
  and returns the number copied. The first finger also drives mouse input.
- `g.gestures.pinch` supplies the midpoint in pixels and a scale ratio
  relative to the preceding frame with the same two fingers. Multiply
  the current zoom by that ratio once per frame.
- `g.gestures.long_press` supplies a contact once after half a second
  within eight points of its start. A second finger cancels the hold.

For a GUI over a game, feed the events from `game.next_event` into
`gui.feed`. Before `gui.frame`, assign `ui.safe = game.safe_area(&g)`
and `ui.gestures = g.gestures`. After `gui.draw.frame`, call
`game.set_keyboard(&g, gui.wants_text_input(&ui))`. Present once with
`await game.end(&mut g)`. See [the HUD example](../examples/hud/src/main.gyr)
for a panel that lets the player edit a label and drag the ball outside
the panel. Run `gyr run examples/hud --target ios-sim-aarch64` from the
repository root. On a [configured iPhone](#run-on-an-iphone), run
`gyr run examples/hud --target ios-aarch64`, enable **tilt to move** and
tilt the phone from a flat position. Pausing stops sampling.

## Device information and motion

Import `mobile` from the standard library. The functions run on the app's
main task and work before `win.open`. No GUI or game dependency is needed.

| Call | Result |
|---|---|
| `mobile.device()` | An optional `Device` with UTF-8 `model`, `system` and `version` fields and a `simulator` flag. The model is a family such as "iPhone". |
| `mobile.battery_level()` | An optional `f32` from 0 to 1. An empty battery reads `Some(0.0)`. |
| `mobile.battery_state()` | `BatteryState.Unplugged`, `Charging`, `Full` or `Unknown`. |
| `mobile.low_power_mode()` | Whether Low Power Mode is on. |
| `mobile.orientation()` | Physical orientation, including `FaceUp` and `FaceDown`. The first reading can be `Unknown`. |
| `mobile.interface_orientation()` | The scene's orientation, which can stay fixed while the phone rotates. Use this for layout. |

Both orientation calls return `mobile.Orientation`. The four upright values
are `Portrait`, `PortraitUpsideDown`, `LandscapeLeft` and `LandscapeRight`.
The landscape names follow UIKit's device and interface conventions,
respectively.

### Reading motion

For either sensor, add a purpose string to the app's existing `[ios]`
table. Gyr includes Core Motion and writes
[`NSMotionUsageDescription`](https://developer.apple.com/documentation/bundleresources/information-property-list/nsmotionusagedescription)
in the app's Info.plist. Use up to 512 UTF-8 bytes of nonblank text without
control characters.

```toml
[ios]
motion_usage = "Move the ball by tilting your phone."
```

Read only the sensors you need, starting when the user enables the
feature. Poll once per frame. For example, in a portrait game you can
map the horizontal component of acceleration to the speed of a ball.

```gyr
use mobile

fn tilt_speed() -> f32 {
    if let Some(a) = mobile.accelerometer() {
        return a.x * 200.0
    }
    0.0
}
```

The first read starts updates at a requested 60 Hz. Both
`mobile.accelerometer()` and `mobile.gyroscope()` return `Option<mobile.Motion>`
immediately. A sample has `x`, `y` and `z` components in device coordinates
and a `timestamp_us` in microseconds since boot. Consecutive reads can
return the same sample. Acceleration includes gravity and is measured
in g. Rotation rate is in radians per second.

`None` may mean the first sample hasn't arrived. Check
`mobile.accelerometer_status()` or `mobile.gyroscope_status()` without
starting updates. `SensorStatus` distinguishes `Unavailable`,
`MissingDescription`, `Undetermined`, `Denied` and `Available`.
On systems that report motion authorization, the initial status can be
`Undetermined` until the first request.

Call `mobile.stop_motion()` when finished. It stops both sensors and
physical orientation monitoring. Leaving the foreground or closing the
window also stops these services and battery monitoring. Reading again
starts the requested service.

### Display controls

- `mobile.keep_screen_awake(true)` disables the idle timer while the app
  is active. Pass `false` when done. An active request resumes after a
  temporary interruption and ends when the window closes.
- `mobile.brightness()` returns an optional fraction. `mobile.set_brightness(0.8)`
  accepts finite values from 0 to 1. `mobile.restore_brightness()` restores
  the preceding setting if the user hasn't changed it. Gyr also attempts
  this restoration when the scene becomes inactive or the window closes.

The setters return `false` when unavailable. Simulator supports device
information, interface orientation and the idle timer. It reports no
physical battery, backlight control or raw motion samples. See the
[Android guide](android.md#shared-mobile-apis) for device services there.
Desktop targets return `None`, `Unknown`, `Unavailable` or `false`.

## Haptic feedback

Request a short pulse when an action takes effect. For example, the
checklist uses a selection tick when a row changes and a success pattern
when the user adds an item. Scrolling past a row produces no feedback.

```gyr
if gui.checkbox_bind(ui, &m.items[i], &mut m.packed[i]) {
    let _ = gui.haptic(gui.Haptic.Selection)
}
```

`win.haptic(effect)` and `gui.haptic(effect)` act on the foreground scene.
In a game use `game.haptic(&g, effect)`. All three modules expose the same
`Haptic` type.

- Use `Selection` for a change of selection.
- Use `Light`, `Medium`, `Heavy`, `Soft` or `Rigid` for an impact with a
  preset feel. For variable strength, pass `Impact(strength)` with an
  `f32` greater than zero and at most one. Invalid values return `false`.
- Use `Success`, `Warning` or `Error` to signal the outcome of an action.

If you can anticipate an impact, call `game.prepare_haptic(&g, game.Haptic.Heavy)`
as the objects approach. Call `game.haptic(&g, game.Haptic.Heavy)` once
when they collide. Preparation is optional and silent. The app releases
prepared generators when the scene loses focus or the window closes.
`win.prepare_haptic(effect)` and `gui.prepare_haptic(effect)` work the same way.

`win.haptics_supported()`, `gui.haptics_supported()` and
`game.haptics_supported(&g)` report hardware support. Simulator, desktop
hosts and headless games return `false`. You can skip the check and request
feedback directly. Preparation and playback return `false` when unavailable
or inactive. A `true` result means the app sent the request to UIKit.
System settings can suppress the pulse, so keep visual feedback too.

To check the feel on a phone, [run Rally on the device](#run-on-an-iphone).
The impact grows stronger as the ball speeds up. Holding to restart
produces a separate rigid tap. These effects work even if audio fails to open.

## Audio playback

The iOS game starter includes `audio`. For an existing app, add the
dependency under `[deps]`.

```toml
[deps]
audio = { lib = "audio" }
```

Open the device once from your main task. Load a clip from the bundle,
play it on each hit, and close the device when the game ends. The mixer
continues to play between frames, including while a GUI waits for input.

```gyr
var a = audio.open().unwrap()
let hit = audio.load_wav(&mut a, "assets/hit.wav").unwrap()
while game.begin(&mut g) {
    while let Some(e) = game.next_event(&mut g) {
        if let win.Event.MouseDown { button: win.Button.Left, .. } = e {
            let _ = audio.play_sound(&mut a, hit)
        }
    }
    await game.end(&mut g)
}
audio.close(a)
```

Gyr links AudioToolbox and AVFAudio. The same 44.1 kHz stereo mixer
supports [effects, PCM and compressed music](game.md#streaming-audio)
on iOS and desktop. AudioQueue pulls samples on a system thread. Continue
pumping file streams from the application as described in the game guide.

Playback uses the ambient category, which mixes with other apps and
respects Silent Mode. The app pauses its queues while its scene is
inactive. It resumes them in the foreground unless an [audio interruption](https://developer.apple.com/documentation/avfaudio/handling-audio-interruptions)
prevents automatic resumption. If the user chooses to play again after
an interruption, call `session.resume()` with `use audio.session`. It
returns whether the session and queues restarted. Individually paused
voices stay paused. Background playback is outside this app lifecycle.

## Microphone input

Provide a specific explanation for the iOS permission alert. The text
must be nonblank, at most 512 UTF-8 bytes and free of control characters.
Gyr writes it to `NSMicrophoneUsageDescription` in the app's Info.plist.

```toml
[ios]
microphone_usage = "Record a voice note for this game."
```

With `use audio.record`, call `await record.request_permission()` from
a user action such as tapping Record. It yields to UIKit and returns
true only when access is granted. To check without prompting, use
`record.permission()`. It returns `Permission.MissingDescription`,
`Undetermined`, `Denied` or `Granted`.

`record.open()` never prompts. If access is missing, it returns
`Err(record.Error.System)` and leaves playback alone. A running recorder
switches the session to play-and-record, which can play through Silent
Mode. Closing it restores ambient output if a player remains open. See
[recording and effects](game.md#recording-and-effects) for reading mono
samples and saving them to a file. `record.buffered()` accepts samples
from the caller without requiring microphone permission.

## Test the integration

```sh
./test/run.sh ios test/ios
GYR_IOS_SMOKE=1 ./test/run.sh ios
```

The first command checks the objects, header, archive, manifests, app
driver, input queue and haptic requests. Synthetic device readings check
the motion, battery and display APIs. The tests compile both starters
for device and Simulator and link with real Apple SDKs when installed.
The second requires Apple silicon, Xcode and an iOS 17 or newer simulator
runtime compatible with iPhone 15. It creates a temporary iPhone, tests
the C ABI and Metal readback, and uses XCTest to drive a Gyr app. The
live checks cover URL delivery, UDP, sandbox files, font rendering,
GUI scrolling, keyboard focus, a long press in a game, the fallback when
haptics are unavailable, device information, orientation, the idle timer,
audio playback, foreground resumption and reopening the audio device. A synthetic
microphone checks input callbacks and failure recovery without prompting.
The script shuts down and deletes its own device on exit.
