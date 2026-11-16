// std.hw: what comptime code can ask of the part (doc.pdf, "comptime can
// ask"). So far has(T): whether the part's manifest lists an engine for
// the accelerated trait T (docs/accel.md §7), the answer a driver or a
// project branches on at compile time:
//
//     use std.hw
//     use std.crypto.sha256.Sha256
//     const FAST_HASH: bool = comptime hw.has(Sha256)
//
// T is a trait of a module of the standard library that states its ACCEL
// (Sha256, Aes128, Rng, Crc32). hw.has asks the manifest, not mote.toml:
// it is true on the RP2350 for Sha256 even where `[accel] sha256 =
// "software"` keeps the software in use (mote size --accel says which).

// Whether the part has an engine for the accelerated trait T. Only the
// comptime interpreter runs it.
#[comptime]
#[intrinsic]
pub fn has(t: type) -> bool
