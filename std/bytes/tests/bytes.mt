// std.bytes under `mote test` (docs/tools.md §2): CRC-8/SMBUS, the varint
// coding at its length boundaries, and a frame back through from_bytes.
// test/bytes holds the longer round trips that run in the simulator.
use std.bytes

const CHECK: [u8; 9] = "123456789"

#[test]
fn crc8_check_value() {
    assert(bytes.crc8(&CHECK) == 0xF4)
}

#[test]
fn crc8_appended_checks_to_zero() {
    var all: [u8; 10] = [0; 10]
    for i in 0..9 {
        all[i] = CHECK[i]
    }
    all[9] = bytes.crc8(&CHECK)
    assert(bytes.crc8(&all) == 0)
}

fn trip(v: u32, len: usize) {
    var out: [u8; ..5] = []
    assert(bytes.put_varint(&mut out, v as varint).is_ok())
    assert(out.len() == len && bytes.varint_len(v as varint) == len)
    match bytes.get_varint(&out) {
        Ok(r) => assert(r.value == v && r.len == len),
        Err(_) => assert(false),
    }
}

#[test]
fn varint_lengths() {
    trip(0, 1)
    trip(127, 1)
    trip(128, 2)
    trip(300, 2)
    trip(16383, 2)
    trip(16384, 3)
    trip(0xFFFFFFFF, 5)
}

#[test]
fn varint_too_small_buffer() {
    var out: [u8; ..1] = []
    assert(bytes.put_varint(&mut out, 300 as varint).is_err())
    assert(out.len() == 0)
}

#[test]
fn varint_cut_short() {
    let coded: [u8; 1] = [0xAC]
    assert(bytes.get_varint(&coded).is_err())
}

struct Pair wire { a: u16, b: u8 }

#[test]
fn wire_round_trip() {
    let p = Pair { a: 0x1234, b: 7 }
    let b = p.to_bytes()
    assert(b.len() == 3 && b[0] == 0x34 && b[1] == 0x12 && b[2] == 7)
    match bytes.from_bytes<Pair>(&b) {
        Ok(q) => assert(q.a == 0x1234 && q.b == 7),
        Err(_) => assert(false),
    }
}

#[test]
fn frame_ends_in_zero() {
    let data: [u8; 3] = [1, 0, 2]
    let f = bytes.frame(data)
    assert(f[f.len() - 1] == 0)
    for i in 0..f.len() - 1 {
        assert(f[i] != 0)
    }
}

// A sequential array of a variable-mode enum (docs/enums.md §9): its
// memory format is its wire format, the length prefix then each tag and
// its payload; from_bytes walks it and rejects an invalid tag, an invalid
// bool in a payload, a final element cut short and a length above N.
enum Msg { Byte(u8), Word(u16), Flag(bool) }

fn msgs() -> [u8; 9] {
    var m: [Msg..; ..8] = [Msg.Byte(7), Msg.Word(0x1234), Msg.Flag(true)]
    m.to_bytes()
}

fn verdict(b: &[u8]) -> u8 {
    match bytes.from_bytes<[Msg..; ..8]>(b) {
        Ok(_) => 0,
        Err(bytes.Error.Tag) => 1,
        Err(bytes.Error.Length) => 2,
        Err(_) => 3,
    }
}

#[test]
fn sequential_round_trip() {
    let b = msgs()
    assert(b[0] == 7 && b[1] == 0 && b[2] == 7 && b[3] == 1 && b[4] == 0x34)
    assert(b[5] == 0x12 && b[6] == 2 && b[7] == 1)
    var sum: u16 = 0
    match bytes.from_bytes<[Msg..; ..8]>(&b) {
        Ok(m) => {
            for x in &m {
                match x {
                    Msg.Byte(v) => {
                        sum += v as u16
                    }
                    Msg.Word(w) => {
                        sum += w
                    }
                    Msg.Flag(f) => {
                        if f {
                            sum += 1
                        }
                    }
                }
            }
        }
        Err(_) => assert(false),
    }
    assert(sum == 0x1234 + 8)
}

#[test]
fn sequential_invalid_tag() {
    var b = msgs()
    b[6] = 9
    assert(verdict(&b) == 1)
}

#[test]
fn sequential_invalid_bool() {
    var b = msgs()
    b[7] = 2
    assert(verdict(&b) == 1)
}

#[test]
fn sequential_truncated() {
    var b = msgs()
    b[0] = 6
    assert(verdict(&b) == 2)
}

#[test]
fn sequential_length_above_capacity() {
    var b = msgs()
    b[0] = 9
    assert(verdict(&b) == 2)
}
