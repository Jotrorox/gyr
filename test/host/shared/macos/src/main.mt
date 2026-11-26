// mote: size --host macos-aarch64
// A program that imports libm's hypot and zlib's crc32 through bindgen
// (docs/host.md §19): libm is libSystem's, so
// zlib is a second LC_LOAD_DYLIB, and the C imports are bound by flat
// lookup (any library), the runtime's own from libSystem (library 1).
use c.m
use c.zlib

static NUMS: [u8; 9] = [0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39]

fn main() -> u8 {
    let h = m.hypot(3.0, 4.0)
    let c = zlib.crc32(0, &NUMS[0], 9)
    if h == 5.0 && c == 0xCBF43926 { 0 } else { 1 }
}
