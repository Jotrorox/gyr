// mote: check --host linux-aarch64
// libm's hypot and zlib's crc32 called from Mote through bindgen
// (docs/host.md §19): the imports make the image dynamic, the loader binds
// them into the GOT, and Mote calls through it. Its output is
// test/hw/host/libm.out on both AArch64 hosts.
use c.m
use c.zlib
use fmt.sink
use os.stdio

static DIGITS: [u8; 9] = [0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39]

fn main() -> u8 {
    var out = stdio.stdout()
    let h = m.hypot(3.0, 4.0)
    let f = m.hypotf(5.0, 12.0)
    let c = zlib.crc32(0, &DIGITS[0], 9)
    let _ = sink.print(&mut out, "hypot(3, 4) = {}\nhypotf(5, 12) = {}\n", h, f)
    let _ = sink.print(&mut out, "crc32(\"123456789\") = {}\n", c)
    if h == 5.0 && f == 13.0 && c == 0xCBF43926 { 0 } else { 1 }
}
