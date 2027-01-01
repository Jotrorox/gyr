# Android applications

Gyr builds signed APKs and Android App Bundles (AABs) with native
ARM64 or x86-64 libraries and a bundled
[NativeActivity](https://developer.android.com/reference/android/app/NativeActivity)
subclass. Write your app in Gyr. The compiler builds the Android bridge
with `javac` and [D8](https://developer.android.com/tools/d8). The interactive
starter uses the same Gyr source as the [iPhone starter](ios.md). It
draws a planet with Vulkan and lets you drag the sun to change the light.

For one project that also builds an iPhone app, see the
[shared mobile guide](mobile.md). It covers the four starters and how to
switch targets without changing the source or manifest.

## Build your first APK

On macOS or Linux, install a JDK (tested with Java 17), `zip`, and the Android
SDK. In Android Studio's SDK Manager, install an Android SDK Platform (API 33 or newer),
Build Tools 35 or newer, Platform Tools, and a side-by-side NDK (tested with
r28). With the command-line tools installed, one working selection is

```sh
sdkmanager "platform-tools" "platforms;android-36" "build-tools;36.0.0" "ndk;28.2.13676358"
```

With `gyr` on your path, run

```sh
gyr android doctor
gyr new Orbit --target android
cd Orbit
gyr package
```

This writes **Orbit.apk** in the current directory. It uses the release
optimization profile and a local development signature by default. You can
build it without a device, Gradle project, or Java or Kotlin files in your project.
Use `gyr build -o Orbit-dev.apk` for the project's usual optimization
profile. Both commands refuse to overwrite existing files. Use a fresh
`-o` path to keep multiple builds.

Gyr checks `ANDROID_HOME`, then `ANDROID_SDK_ROOT`, then
`~/Library/Android/sdk` on macOS or `~/Android/Sdk` on Linux. It selects
the newest numbered SDK Platform, Build Tools and NDK under that SDK.
Set `ANDROID_NDK_HOME` or `ANDROID_NDK_ROOT` to select an NDK directly.
Set `JAVA_HOME` to select a JDK. Otherwise Gyr looks for Android Studio's
bundled runtime in the default installation directory and falls back to
`java`, `javac`, `jar` and `keytool` on your path. `gyr android doctor`
prints the selected tools and reports missing components.

## Run on a phone or emulator

Connect an authorized [arm64-v8a](https://developer.android.com/ndk/guides/abis#arm64-v8a)
phone with USB debugging enabled, or create an ARM64 virtual device in
Android Studio's Device Manager. The starter needs Vulkan. From the
project directory, run

```sh
gyr android devices
gyr run
```

Gyr checks the ABI and API level of connected devices. If exactly one
matches, Gyr uses it. If several match, choose a serial. With no match,
Gyr boots the profile for the selected ABI with the highest compatible API
level, breaking ties by name. It waits up to three minutes for startup
and leaves the emulator running. Gyr never downloads an emulator image.

```sh
gyr run --device emulator-5554
gyr run --device avd:Pixel_8 --logs
gyr run --target android-x86_64 --device avd:IntelPhone
```

Use the serial or `avd:NAME` printed by `gyr android devices`. An explicit
`--device` overrides `ANDROID_SERIAL`. Set `GYR_ANDROID_HEADLESS=1` to
start an emulator without a window or sound.

By default, `run` returns after launch. Add `--logs` to follow this app's
`os.stdio` output and runtime traps. Gyr resolves trap offsets against
the current build and prints the source file, line and column when
available. Ctrl-C stops the log stream and leaves the app running.

Gyr caches the bridge bytecode separately so editing Gyr code skips
the Java build. An unchanged debug-signed APK can also be reused. Apps
with external C link inputs or a custom signing key always go through
linking and signing. Pass `--no-cache` to bypass the build cache. Before
installing, Gyr compares the APK with the installed copy. If the bytes
match, it just restarts the activity. Otherwise it uses
[`adb install -r`](https://developer.android.com/tools/adb) to preserve
private app data when the application ID and signing key stay the same.

## Build a touch interface

The GUI starter is a packing list. Tap a row to check it, swipe to
scroll, or type in the search field to filter it. Rotate the device or
drag the split-screen divider to see the layout adapt. The app saves the
checked items in Android's activity state.

```sh
gyr new DayHike --target android --template gui
gyr run DayHike
gyr package DayHike
```

In an existing Android app, add `gui = { lib = "gui" }` under `[deps]`.
Implement `declare` to lay out the widgets and `update` to read the
answers. In `async fn main()`, call
`let _ = await app.run("Day hike", 360, 640, &mut model)` after importing
`gui.app`. Android determines the actual window size. The model stays
alive across resizes, including when Android replaces the Vulkan surface.

- **Layout.** The GUI host places controls and overlays within the safe
  area. The renderer still clears the entire window. Coordinates are
  drawable pixels. Divide the usable width by `ui.tree.scale` to compare
  it with a breakpoint in density-independent pixels. Recompute the
  layout on each frame and keep widget IDs stable across layouts.
- **Touch.** Built-in themes use control rows at least 48 dp high. A
  finger drag inside a scroll area moves its contents. A quick release
  coasts, and touching again stops it. A swipe across a row cancels
  the tap. Sliders and scrollbars keep their own drag behavior.
- **Editing.** Focusing a text field requests the keyboard. Multiline
  and password fields select the corresponding input mode. Double-tap
  a word to select it. When the keyboard changes the safe area, a
  scrollable parent brings the focused field back into view.
- **Drawing.** `gui.app.run` waits for input when the UI is still. For a
  custom loop, use `await gui.wait(&mut h, &mut ui, &mut w)` with
  `gui.draw.begin` and `await gui.draw.end`. Use `gui.redraw(&mut h)` when
  a model change needs another frame. A loop that presents on every
  iteration will keep drawing.

The Android executor polls ready tasks once per display tick. When no
task is ready it stops requesting display callbacks. Window events,
timer deadlines and descriptor readiness wake the activity looper.
A visible split-screen pane can redraw even when the other pane has
input focus. Window coordinates stay upright across rotation. Gyr
lets Android's compositor rotate the image on surfaces that support
the identity transform.

## Shared mobile APIs

Use `gyr new Checklist --target android --template mobile-gui` for a
packing list with an Add button. Try `gyr new Rally --target android
--template game2d` for a touch game with sound. Both also run on iOS.

- `gui.content_size(ui)` gives usable pixels after insets. `ui.safe`
  reports the four edges. `ui.gestures` and `g.gestures` report pinch
  and long press.
- `win.haptic`, `gui.haptic` and `game.haptic` use Android view feedback.
  Impact strength maps to light, medium and heavy effects. Android has
  no preparation step, so `prepare_haptic` returns `false`.
- `audio.open()` starts the stereo mixer through AAudio. The activity
  pauses playback in the background. For direct PCM16 output, see
  [activity services](#activity-services).
- `mobile.device()` reports model, Android version and an emulator hint.
  Power and display APIs read the battery, power saver and screen settings.
  `mobile.set_brightness` and `mobile.keep_screen_awake` affect the app's
  foreground window. `mobile.restore_brightness()` returns control to Android.
- `mobile.orientation()` starts accelerometer updates to estimate physical
  orientation. `mobile.interface_orientation()` reads the window orientation.
  The shared motion API uses g and radians per second. The lower-level
  `os.android` accelerometer reports m/s². Stop updates with `mobile.stop_motion()`.
- `mobile.save_state` and `mobile.saved_state` use the same activity
  snapshot as their `os.android` counterparts.

## Configure the app

The generated `gyr.toml` selects `android-aarch64`. You can also use
`--target android` on an existing mobile project. A project can contain
both `[android]` and `[ios]` settings.

```toml
[target]
host = "android-aarch64"

[app]
name = "Orbit"
identifier = "com.example.orbit"
version = "1.0.0"
# icon = "icon.png"

[android]
min_sdk = 28
version_code = 1
# target_sdk = 36
# internet = true
# permissions = ["CAMERA", "VIBRATE"]
# abis = ["arm64-v8a", "x86_64"]
# icon_background = "#103B32"
# splash_background = "#F5FAF8"
# splash_icon = "logo.png"
# release_keystore = "../keys/upload.p12"
# release_key_alias = "upload"
```

- Choose a unique identifier with at least two dot-separated segments.
  Each must start with an ASCII letter and contain only letters, digits
  and underscores. Stick to letters and digits to share an ID with iOS.
- The display name also supplies the default filename. Use a square PNG
  for the icon and splash art, 16 to 1024 pixels wide. Android accepts
  8-bit RGB or RGBA and indexed color. A 1024-pixel RGB or RGBA image
  works on both Android and iOS.
- The minimum Android API level is 28. `min_sdk` selects the NDK target
  and the `__ANDROID_API__` value for C headers. The target API defaults to
  the newest installed SDK Platform. Set `target_sdk` explicitly to keep it
  stable across machines. It must be at least `min_sdk`.
- Increment `version_code` for published updates. The user-visible
  version comes from `[app] version`. Set `internet = true` to request
  `android.permission.INTERNET`. The starter requests no permissions.
- Declare up to 32 permissions by their uppercase Android suffix. For
  example, `"CAMERA"` adds `android.permission.CAMERA` to the manifest.
  For permissions that require consent, also request access at runtime.

### Launcher and splash screen

Set `[app] icon` to a project-relative PNG. Adding `[android] icon_background`
turns it into an [adaptive launcher icon](https://developer.android.com/develop/ui/views/launch/icon_design_adaptive).
Use a transparent foreground with the important artwork near the center
so launchers can mask its edges. Without a background Gyr uses the original
PNG as the launcher icon.

Set `splash_background` or `splash_icon` to enable a launch theme. The
background defaults to the icon background, then white. The logo defaults
to the app icon. Both background settings take opaque `"#RRGGBB"` colors.
Gyr generates a launch drawable for API 28–30 and the
[system splash theme](https://developer.android.com/develop/ui/views/launch/splash-screen)
for API 31 and up. The app still has one activity.

## Package for distribution

| Command | Result |
|---|---|
| `gyr package` or `gyr package --format apk` | Optimized, installable APK |
| `gyr package --format aab` | Optimized Android App Bundle for generating APKs |
| `gyr package --release` | APK signed with your configured key and a native symbols ZIP |
| `gyr package --release --format aab` | Signed bundle with native symbols in the bundle and in a separate ZIP |

### Choose the architectures

By default, `package` includes the project target's ABI. Set
`abis = ["arm64-v8a", "x86_64"]` under `[android]` to include both. Gyr
compiles the project separately for each architecture. A universal APK
contains both libraries. Bundletool can select just the device's library
when generating APKs from a bundle. `build` and `run` still use only their
selected target, either `android-aarch64` (alias `android`) or
`android-x86_64`.

For prebuilt C inputs in a dual-ABI project, put one copy under each
ABI directory and use a path such as `archives = ["native/{abi}/libmap.a"]`
under `[c.android]`. Both copies are recorded in `gyr.lock`. See
[platform-specific inputs](mobile.md#isolate-platform-code) to pair these
with iOS libraries. Use a literal path
for a project with a single native archive.

### Build a bundle

Install `unzip` and [bundletool](https://github.com/google/bundletool/releases)
(tested with 1.18.3). Put a `bundletool` launcher on your path or point
`GYR_ANDROID_BUNDLETOOL` at the standalone JAR. From the project directory,
try a local build before configuring distribution credentials.

```sh
export GYR_ANDROID_BUNDLETOOL="$HOME/tools/bundletool-all-1.18.3.jar"
gyr android doctor
gyr package --format aab -o local.aab
java -jar "$GYR_ANDROID_BUNDLETOOL" build-apks --bundle=local.aab --output=local.apks
java -jar "$GYR_ANDROID_BUNDLETOOL" install-apks --apks=local.apks --device-id=emulator-5554
```

Gyr compiles the resources in protobuf format, creates the base module
and uses [bundletool](https://developer.android.com/tools/bundletool) to
build and validate the bundle. It signs and verifies the AAB with the JDK's
`jarsigner`. Install the generated APKs on the device. For the usual edit
and run cycle, `gyr run` builds an APK directly.

## Sign a build

Gyr uses the standard Android development key at
`~/.android/debug.keystore`, creating it with `keytool` if needed.
**Use your own signing key for distribution.** Supply the following
environment variables through your shell or build system. Keep private
keys and passwords out of the project and source control.

| Variable | Value |
|---|---|
| `GYR_ANDROID_KEYSTORE` | Path to an existing keystore |
| `GYR_ANDROID_KEY_ALIAS` | Alias of the key to sign with |
| `GYR_ANDROID_STORE_PASS` | Keystore password |
| `GYR_ANDROID_KEY_PASS` | Optional key password, defaults to the keystore password |

For `gyr package --release`, you can also set `release_keystore` and
`release_key_alias` under `[android]`. Relative keystore paths in the
manifest start at the project directory. Environment variables override
those settings. Passwords are read only from the environment. The
command fails if the key, alias or store password is missing. The standard
`androiddebugkey` alias is refused. Keep the keystore outside `assets/`.

The manifest signing settings apply only to `package --release`. A full
set of signing environment variables also selects that key for ordinary
builds, so scope those variables to the release job. `run --release` and
`build --release` select speed optimization for development.

Run `gyr package --release -o Orbit-release.apk` with these settings. Gyr links each
library for [16 KB pages](https://developer.android.com/guide/practices/page-sizes),
stores it uncompressed, aligns it with `zipalign`, then signs and verifies
the APK with [apksigner](https://developer.android.com/tools/apksigner).
An existing install signed by another key cannot be updated in place.
Use the original key or a different application ID to keep its data.

### Symbolicate native crashes

`package --release` saves `<output>.symbols.zip`. Add `--native-symbols`
to a local package to get the same output. Archive this ZIP with the
corresponding build. It contains an unstripped `libgyr.so` for each ABI,
with Gyr function names, DWARF source lines and the same ELF build ID
as the stripped library shipped to the device. AABs also carry these files
under `BUNDLE-METADATA/com.android.tools.build.debugsymbols/`.

For example, with the NDK's LLVM tools on your path, replace the example
address with the relative program counter for `libgyr.so` from the crash.

```sh
unzip Orbit-release.apk.symbols.zip -d symbols
llvm-addr2line -f -e symbols/arm64-v8a/libgyr.so 0x1234
```

## Write native code

[NativeActivity](https://developer.android.com/ndk/reference/group/native-activity)
owns the window and the main thread. Use `async fn main()` and yield between
frames with `await dev.present()`. The platform pauses a hidden activity
and recreates the Vulkan surface
when the window returns. A program managing its own loop can instead
export `pub extern "C" fn gyr_frame() {}` for one step per callback.

- `win` reports drawable pixels, density, safe area, focus and touch
  events. Present a frame before waiting for a tap so Android has a
  visible surface to target. The first finger also supplies mouse events.
  `gfx.sysfont` discovers faces under `/system/fonts`.
- Place resources under the project's `assets/` directory. For example,
  `let n = file.read_asset("levels/one.txt", &mut buf).unwrap()` reads
  `assets/levels/one.txt` into a byte buffer after `use os.file`.
  APK assets may be compressed. For writable files, start from
  `os.path.home_dir`, which points at the application's private storage.
- Add position-independent objects and archives for the chosen ABI with `[c] objects`
  and `archives`. Use `[c.android] shared = ["z"]` for an NDK system library.
  Gyr links `android`, `log` and `vulkan` for the bridge.
- `gyr check`, `gyr ir --verify`, `gyr size` and `gyr build --asm` work
  without an SDK. To embed Gyr exports in an existing NDK project, use
  `gyr build --lib --target android math.gyr -o libmath.a` or choose
  `-o math.o`. Both outputs come with a C header.

## Activity services

The window renders edge to edge. Use `win.safe_area` for system bars,
cutouts and the soft keyboard. Call `win.set_status_bar(&w, true)` for
light icons on a dark background, or pass `false` for dark icons.
`win.set_keyboard(&w, true)` requests the keyboard. Consume committed
UTF-8 input through `Event.Text` and editing keys through `Event.KeyDown`.
Pass `false` to dismiss the keyboard. Use `win.clipboard_set(text)`,
`win.clipboard_get(&mut buf)`, `win.set_title(&w, title)` and
`win.open_url(url)` from the activity's main loop.

Add `use os.android` in an Android source file for the following services.
Use a `.android.gyr` suffix to keep them separate from a shared mobile UI.

| Task | API |
|---|---|
| Back navigation | By default Android handles Back. `android.handle_back(true)` delivers Back as `win.Key.Escape` when the keyboard hasn't consumed it. Call `android.finish()` to close the activity. |
| Lifecycle | Watch `Event.Focus` for pause and resume. Call `android.save_state(bytes)` when the state changes. Read the last snapshot with `android.saved_state(&mut buf)` at startup. Android may restore it when recreating the task. The limit is 64 KiB. Use private files for durable data. |
| Permissions | Check `android.granted("CAMERA")`, then call `android.request_permission("CAMERA")` from the action that needs access. Read `android.permission_status()` after the dialog. |
| File picker | Call `android.pick_file("text/plain")`. When `android.picker_status()` is `android.Status.Accepted`, use `android.open_picked()` for an optional read-only `os.file.File`. Close it with `file.close`. |
| Sharing | `android.share_text(text)` and `android.share_picked()` open Android's chooser. The latter grants the receiving app temporary read access to the selected document. |
| Feedback | `android.haptic()` requests system feedback. `android.vibrate(ms)` requires `"VIBRATE"` in the manifest. |
| Sound | Start one stereo output with `android.audio_start(48000)`. `android.audio_write(&samples)` accepts interleaved PCM16 and returns an optional count of samples written. Retry unwritten samples on a later frame. Call `android.audio_stop()` when done. |
| Motion | Call `android.enable_sensor(sensor, true)`, then `android.sample(sensor)` for the latest optional XYZ reading. Choose `android.Sensor.Accelerometer` (m/s² including gravity) or `android.Sensor.Gyroscope` (rad/s). Pass `false` to disable. |

Only one permission or picker request can be pending. A successful call
means the request was accepted for processing. Recheck the status on
subsequent frames, including after focus returns. It moves from `Idle`
through `Pending` to `Accepted` or `Rejected`, and can go straight to
`Accepted` for an existing grant. Handle unavailable services and
cancelled dialogs. Audio and sensor updates pause with the activity.

The target currently supports one native activity. App arguments and
32-bit ABIs are unsupported.

## Run the Android tests

`./test/run.sh android` checks the compiler and packaging commands without
an SDK. Set `GYR_ANDROID_SDK_TEST=1` to build a real APK and exercise
multi-ABI release signing with a temporary key. If bundletool is available,
the test also builds and verifies a signed AAB.
For the live test, set `ANDROID_HOME` and select a running ARM64 emulator
with `ANDROID_SERIAL`, then run `GYR_ANDROID_SMOKE=1 ./test/run.sh android`.
The test installs a temporary app, checks assets, private storage, Vulkan
presentation, keyboard input, Back, touch, clipboard, resume and state
restoration after process death. It also waits on a timer, taps a GUI
checkbox, scrolls the list, edits a field and triggers an assertion to
check source locations in the log stream. It then uninstalls the temporary
app. Run `gyr test lib/gui/tests` for deterministic gesture and layout tests
without a device.

### Measure idle rendering and scrolling on a phone

Use the DayHike project from [Build a touch interface](#build-a-touch-interface)
and a phone that exposes SurfaceFlinger latency statistics over ADB.
From the repository root, select the phone's serial from `gyr android devices`.
Set `ANDROID_HOME` or put `adb` on your path.

```sh
export ANDROID_SERIAL=your_phone_serial
gyr run DayHike --release
test/android/frames.sh com.example.DayHike
```

Keep the list visible in portrait with the keyboard closed. Follow the
prompts to leave it still for three seconds, then scroll continuously for
four seconds. An idle list should present zero new frames. Compare the
median and 95th percentile of the recent presentation intervals with the
display period (16.7 ms at 60 Hz). SurfaceFlinger keeps a short history,
and pauses between swipes count toward the intervals. Repeat on each
device of interest. Measuring power use requires separate profiling.
