// mote: size --sim --target attiny85
// Round trips of three wire structs through to_bytes and from_bytes
// (docs/bytes.md §2): doc.pdf's Sample, a struct with byte order in its
// type, an enum with payloads, bit fields and a bool, and one with an
// Option and a Result; and what from_bytes refuses: a bad enum tag, a bool
// that is neither 0 nor 1, an Option tag beyond Some, a length beyond the
// capacity and one beyond the slice. links.mt has the two structs with
// relative links, varint.mt the varint coding. roundtrip.run.sim expects
// every check to pass.
use std.bytes

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

// doc.pdf's frame.Sample: 2 + 2 + 9 bytes.
struct Sample wire { seq: u16, temp: q<8, 8>, node: [u8; ..8] }

// Byte order in the type, an enum with payloads, bit fields, a bool.
enum Kind { Ping, Data(u8), Range { lo: i8, hi: i8 } }
struct Header wire { magic: u16be, kind: Kind, flags: bits(u8) { urgent: 1, prio: 3, _: 4 }, last: bool }

// Option and Result, little-endian words.
enum Fault { Open, Short }
struct Reading wire { id: u32le, value: Option<i16>, status: Result<u8, Fault> }

fn samples() {
    let s = Sample { seq: 513, temp: -1.5, node: "c6-roof" }
    let b = s.to_bytes()
    check(b.len() == 13 && b[0] == 1 && b[1] == 2 && b[2] == 0x80 && b[3] == 0xfe && b[4] == 7)
    match bytes.from_bytes<Sample>(&b) {
        Ok(t) => check(t.seq == 513 && t.temp == -1.5 && t.node.len() == 7 && t.node[6] == b'f'),
        Err(_) => check(false),
    }
    var long: [u8; 16] = [0xaa; 16]          // more bytes than the type: the first 13 count
    for i in 0..13 { long[i] = b[i] }
    check(bytes.from_bytes<Sample>(&long).is_ok())
    var bad = b
    bad[4] = 9                               // a length beyond the capacity
    if let Err(e) = bytes.from_bytes<Sample>(&bad) { check(e == bytes.Error.Length) } else { check(false) }
    if let Err(e) = bytes.from_bytes<Sample>(&b[0..12]) { check(e == bytes.Error.Short) } else { check(false) }
}

fn headers() {
    let h = Header { magic: 0xcafe as u16be, kind: Kind.Range { lo: -3, hi: 9 }, flags: 0x0b, last: true }
    let b = h.to_bytes()
    check(b[0] == 0xca && b[1] == 0xfe && b[2] == 2)   // big-endian magic, the tag of Range
    match bytes.from_bytes<Header>(&b) {
        Ok(g) => {
            check(g.magic as u16 == 0xcafe && g.last && g.flags.prio == 5 && g.flags.urgent == 1)
            match g.kind {
                Kind.Range { lo, hi } => check(lo == -3 && hi == 9),
                _ => check(false),
            }
        }
        Err(_) => check(false),
    }
    var bad = b
    bad[2] = 3                               // no variant has tag 3
    if let Err(e) = bytes.from_bytes<Header>(&bad) { check(e == bytes.Error.Tag) } else { check(false) }
    bad = b
    bad[b.len() - 1] = 2                     // a bool that is neither 0 nor 1
    if let Err(e) = bytes.from_bytes<Header>(&bad) { check(e == bytes.Error.Tag) } else { check(false) }
}

fn readings() {
    let r = Reading { id: 0x01020304 as u32le, value: Some(-300), status: Err(Fault.Short) }
    let b = r.to_bytes()
    check(b[0] == 4 && b[3] == 1)
    match bytes.from_bytes<Reading>(&b) {
        Ok(q) => {
            check(q.id as u32 == 0x01020304 && q.value.unwrap_or(0) == -300)
            match q.status {
                Err(Fault.Short) => check(true),
                _ => check(false),
            }
        }
        Err(_) => check(false),
    }
    let r2 = Reading { id: 7 as u32le, value: None, status: Ok(200) }
    let b2 = r2.to_bytes()
    if let Ok(q) = bytes.from_bytes<Reading>(&b2) { check(q.value.is_none() && q.status.unwrap_or(0) == 200) } else { check(false) }
    var bad = b2
    bad[4] = 2                               // an Option tag beyond Some
    check(bytes.from_bytes<Reading>(&bad).is_err())
}

fn main() {
    samples()
    headers()
    readings()
}
