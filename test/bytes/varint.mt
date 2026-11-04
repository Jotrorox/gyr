// mote: size --sim --target attiny85
// The varint coding of std.bytes (docs/bytes.md §3): unsigned LEB128, 1 to
// 5 bytes for the 32 bits of a varint. Every length boundary round-trips
// with the length varint_len gives; put_varint into a buffer too small
// leaves it as it was; get_varint refuses a coding longer than 32 bits,
// one not in its shortest form and one cut short, and reads only the
// coding at the start of its bytes. `coded` holds the coding of 300
// (0xac 0x02), which varint.run.sim reads; it expects every check to pass.
use std.bytes

static var checks: u8 = 0
static var fails: u8 = 0
static var coded: [u8; ..5] = []

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

// v's coding: its length, and back to v.
fn varint_trip(v: u32, len: usize) {
    var out: [u8; ..5] = []
    check(bytes.put_varint(&mut out, v as varint).is_ok())
    check(out.len() == len && bytes.varint_len(v as varint) == len)
    match bytes.get_varint(&out) {
        Ok(r) => check(r.value == v && r.len == len),
        Err(_) => check(false),
    }
}

fn varints() {
    varint_trip(0, 1)
    varint_trip(1, 1)
    varint_trip(127, 1)
    varint_trip(128, 2)
    varint_trip(16383, 2)
    varint_trip(16384, 3)
    varint_trip(2097151, 3)
    varint_trip(2097152, 4)
    varint_trip(268435455, 4)
    varint_trip(268435456, 5)
    varint_trip(4294967295, 5)
    check(bytes.put_varint(&mut coded, 300 as varint).is_ok())   // ac 02
    var full: [u8; ..2] = []
    check(bytes.put_varint(&mut full, 16384 as varint).is_err() && full.is_empty())
    let overlong: [u8; 2] = [0x80, 0x00]
    if let Err(e) = bytes.get_varint(&overlong) { check(e == bytes.Error.Varint) } else { check(false) }
    let wide: [u8; 5] = [0xff, 0xff, 0xff, 0xff, 0x10]
    if let Err(e) = bytes.get_varint(&wide) { check(e == bytes.Error.Varint) } else { check(false) }
    let cut: [u8; 2] = [0x80, 0x80]
    if let Err(e) = bytes.get_varint(&cut) { check(e == bytes.Error.Short) } else { check(false) }
    let more: [u8; 3] = [0x05, 0xff, 0xff]   // the coding ends at the first byte
    if let Ok(r) = bytes.get_varint(&more) { check(r.value == 5 && r.len == 1) } else { check(false) }
}

fn main() {
    varints()
}
