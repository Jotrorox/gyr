// mote: check --std ../../std --host macos-aarch64 --manifest
// The macOS AArch64 host manifest (docs/host.md): AAPCS64 Darwin (x18 reserved),
// 16 KB page, dynamic Mach-O64, libSystem.B.dylib import boundary, kqueue,
// pthread + tpidrro_el0, and the typed libSystem import table.
fn main() {}
