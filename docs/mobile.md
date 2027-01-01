# One project for Android and iOS

Start with one directory, one manifest and one entry point. Install the
[Android SDK and NDK](android.md#build-your-first-apk) for Android. Use an
Apple silicon Mac with [Xcode and Simulator](ios.md#run-the-starter) for
the iPhone simulator.

```sh
gyr new MyApp --template mobile
cd MyApp
gyr run --target android
gyr run --target ios-sim-aarch64
gyr package --target android
gyr package --target ios-aarch64
```

The two packages are `MyApp.apk` and `MyApp.ipa`. By default, Android
uses the local debug key and iOS produces an unsigned device IPA.
For distribution, configure [Android signing](android.md#sign-a-build)
or [iPhone signing](ios.md#build-and-sign). Use
`gyr package --target android --release --format aab` for a signed Android
App Bundle. Use `-o` for a fresh output name when keeping several builds.

## Choose a starter

| Command | What runs on either platform |
|---|---|
| `gyr new Orbit --template mobile` | Drag the sun over a shaded planet rendered with Vulkan or Metal. |
| `gyr new Checklist --template mobile-gui` | Type a new item, tap Add, check off rows and swipe to scroll. |
| `gyr new DayHike --template gui` | Filter a packing list, rotate into a wider layout and restore checked items. |
| `gyr new Rally --target android --template game2d` | Drag the paddle, pinch to resize it and hold to restart. Each return plays a note. |

The first three default to `ios-sim-aarch64`. To start with Android as
the default, add `--target android`. For `game2d`, choose a mobile target
explicitly since the default is a desktop game. The generated
`[target] host` is the default for `gyr run`. Passing `--target` overrides
it for one command. Running `gyr package` on a Simulator project creates
a device IPA.

## Share the app

Use the same `[app]` name, identifier, version and optional PNG icon.
Gyr removes hyphens and underscores from the project name when generating
the example identifier. Replace it with a unique reverse-domain name
before publishing. Begin each component with a letter and use only
letters and digits. A square 1024-pixel RGB or RGBA PNG works on both.
Keep deployment settings in the generated `[android]` and `[ios]` tables.

- Use `gui.content_size(ui)` for usable width and height in pixels.
  Divide by `ui.tree.scale` to choose breakpoints. The window API exposes
  `win.safe_area(&w)` and `win.touches(&w, &mut fingers)`. GUI and game
  frames also report pinch and long press through `ui.gestures` or `g.gestures`.
- Put resources in `assets/`. With `use os.file`, read a file using
  `file.read_asset("levels/one.txt", &mut buf)`. A short buffer returns
  an error without a partial read. Use the private home directory for
  files the app writes.
- Use `mobile.save_state(&bytes)` and `mobile.saved_state(&mut buf)`
  for a snapshot up to 64 KiB. Android saves it with activity state and
  UIKit can restore it with the scene. The system can discard a snapshot.
  Keep durable data in files.
- Use `mobile` for device information, battery and display controls.
  `mobile.accelerometer()` returns acceleration in g including gravity.
  `mobile.gyroscope()` returns radians per second. Samples are optional.
  Call `mobile.stop_motion()` when done. On iOS, configure
  [motion usage](ios.md#device-information-and-motion) before reading sensors.
- Request feedback with `gui.haptic(gui.Haptic.Selection)` or
  `game.haptic(&g, game.Haptic.Success)`. Hardware or system settings can
  suppress feedback. The `audio` library mixes stereo audio through AAudio
  on Android and AudioQueue on iOS. The game starter handles unavailable
  audio by continuing silently.

## Isolate platform code

Keep the entry point in `src/main.gyr`. Within a module, use a common
file such as `services.mobile.gyr` and override it with `services.android.gyr`
or `services.ios.gyr` for OS-specific calls. Gyr selects one implementation
for each stem using the [target search order](targets.md). For example,
an Android override can import `os.android` for its document picker.

For prebuilt native code, declare project-relative paths under each
platform's C table. This example uses a different binary for every target.

```toml
[c.android]
objects = ["native/{abi}/map.o"]

[c.ios]
archives = ["native/{target}/libmap.a"]
```

Gyr substitutes `arm64-v8a` or `x86_64` for `{abi}` and `ios-aarch64` or
`ios-sim-aarch64` for `{target}`. A placeholder declares both files.
The lockfile records all declared inputs so that changing targets works
with `--locked`. Each linker sees only the selected inputs and any common
ones from `[c]`. Use literal paths if you only have one variant.
