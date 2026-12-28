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
generated object, `std/hal/ios/main.m`, its bridge header, the plist and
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
  `win.set_status_bar(&w, true)` selects light status bar text.
- The display link pauses when the scene becomes inactive. On return,
  the event queue reports focus loss and regain. Elapsed timers resume
  on the next active frame. Persist important state as it changes.
  Desktop menus, dialogs and window management are unavailable.
- The Metal backend uses the scene's `CAMetalLayer`. The template shows how
  to load a Gyr shader, update a uniform, draw and present. Use
  `gpu.open_compute()` for offscreen work. The `gfx` library can draw text
  with Core Text system fonts. Libraries that require tier 3, including
  `gui` and `game`, are unavailable on these targets.
- The bundle is read-only. Read resources with `os.path.asset` and write
  under the sandbox paths obtained through `os.path.home_dir` and
  `os.path.temp_dir`. Gyr starts the app in its bundle resource directory.
  File and socket operations use Darwin services, subject to iOS permissions.
  `os.roots.system_roots` requires `SSL_CERT_FILE` pointing to a readable
  PEM bundle. Both targets are tier 2. Child processes and Gyr `#[thread]`
  workers are unavailable.

## Test the integration

```sh
./test/run.sh ios test/ios
GYR_IOS_SMOKE=1 ./test/run.sh ios
```

The first command checks the objects, header, archive, manifests, app
driver and input queue. It also links with real Apple SDKs when installed.
The second requires Apple silicon, Xcode and an iOS 17 or newer simulator
runtime compatible with iPhone 15. It creates a temporary iPhone, tests
the C ABI and Metal readback, and uses XCTest to drive a Gyr app. The
live checks cover URL delivery, UDP, sandbox files and font rendering.
The script shuts down and deletes its own device on exit.
