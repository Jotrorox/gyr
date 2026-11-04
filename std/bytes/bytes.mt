// std.bytes: byte images of wire values, varint coding, and COBS + CRC-8
// framing (docs/bytes.md; doc.pdf: "wire layout to_bytes / from_bytes with
// verification, varint coding, COBS + CRC framing"). Tier 0: no data
// stacks; every buffer is a fixed array sized from a type.
//
//     use std.bytes
//     let b = sample.to_bytes()                    // the value's own bytes
//     if let Ok(s) = bytes.from_bytes<Sample>(&b) { ... }   // verified first
//     let f = bytes.frame(sample.to_bytes())       // COBS, CRC-8, delimiter
//     var framed = bytes.Framed(&mut rx, max = 32)
//     let frame = await framed.next()              // the next good frame
//
// v.to_bytes() is a built-in method of every wire value of fixed size: its
// bytes, a [u8; size] (docs/bytes.md §2).

use hal.traits.UartRx

// Why bytes are not a value (from_bytes), or a varint not one (get_varint).
pub enum Error {
    Short,    // fewer bytes than the type, or than the varint, needs
    Tag,      // an enum, Option or Result tag, or a bool, that is not one
    Length,   // a [T; ..N] whose length is beyond N
    Link,     // a relative link outside its array, or not on an element
    Null,     // a zero link where the type has no ?
    Varint,   // a varint longer than 32 bits, or not in its shortest form
}

// ---- from_bytes ------------------------------------------------------------

// The value whose bytes start data, once they verify: data holds at least
// T's size, every bool is 0 or 1, every enum, Option and Result tag names a
// variant, every [T; ..N] length is at most N, and every relative link is
// null only where it is ?&, and otherwise lands on an element of the
// innermost array of its target type around it. Then the bytes are copied
// out (docs/bytes.md §2). T is a wire struct of fixed size, or built from
// them; the compiler makes the verifier for each T.
#[intrinsic]
pub fn from_bytes<T>(data: &[u8]) -> Result<T, Error>

// ---- varint ----------------------------------------------------------------

// A varint's coding is unsigned LEB128: seven bits a byte, least
// significant group first, the top bit set on every byte but the last; 1 to
// 5 bytes for the 32 bits of a varint (docs/bytes.md §3).

// How many bytes v's coding takes.
pub fn varint_len(v: varint) -> usize {
    let x = v as u32
    if x < 0x80 {
        1
    } else if x < 0x4000 {
        2
    } else if x < 0x20_0000 {
        3
    } else if x < 0x1000_0000 {
        4
    } else {
        5
    }
}

// Appends v's coding to out, or Err(Short), out unchanged, when it does
// not fit.
pub fn put_varint<N: usize>(out: &mut [u8; ..N], v: varint) -> Result<(), Error> {
    if out.len() + varint_len(v) > N {
        return Err(Error.Short)
    }
    var x = v as u32
    while x >= 0x80 {
        out.push((x as u8) | 0x80)
        x = x >> 7
    }
    out.push(x as u8)
    Ok(())
}

// A varint read from bytes: its value, and how many bytes its coding took.
// The value is a u32, a varint's range: a varint inside a struct is its
// coding, inline (docs/bytes.md §3), which a fixed-size struct cannot be.
pub struct Varint { pub value: u32, pub len: usize }

// The varint whose coding starts data: Err(Short) when data ends inside
// it, Err(Varint) when it is longer than 32 bits or not the shortest
// coding of its value (a last byte of 0 after others), so each value has
// one coding.
pub fn get_varint(data: &[u8]) -> Result<Varint, Error> {
    var x: u32 = 0
    var shift: u8 = 0
    for i in 0..data.len() {
        let b = data[i]
        if shift == 28 && b > 0x0f {
            return Err(Error.Varint)
        }
        x = x | (((b & 0x7f) as u32) << shift)
        if b & 0x80 == 0 {
            if b == 0 && i > 0 {
                return Err(Error.Varint)
            }
            return Ok(Varint { value: x, len: i + 1 })
        }
        shift = shift + 7
    }
    Err(Error.Short)
}

// ---- CRC-8 -----------------------------------------------------------------

// CRC-8 with polynomial 0x07, initial value 0, no reflection and no final
// XOR (the catalogue's CRC-8/SMBUS; check value 0xF4 for "123456789").
// Appending a CRC to its data makes the CRC of the whole 0, which is how a
// frame is checked. The table is built by the comptime interpreter and
// lives in flash.
fn crc8_table(poly: u8) -> [u8; 256] {
    var table: [u8; 256] = [0; 256]
    for i in 0..256 {
        var c: u8 = i as u8
        for _ in 0..8 {
            if c & 0x80 != 0 {
                c = (c << 1) ^ poly
            } else {
                c = c << 1
            }
        }
        table[i] = c
    }
    table
}

const CRC8: [u8; 256] in flash = comptime crc8_table(0x07)

// One byte through the CRC.
pub fn crc8_update(crc: u8, b: u8) -> u8 {
    CRC8[(crc ^ b) as usize]
}

// The CRC-8 of data.
pub fn crc8(data: &[u8]) -> u8 {
    var crc: u8 = 0
    for b in data {
        crc = crc8_update(crc, b)
    }
    crc
}

// ---- framing: COBS + CRC-8 + a zero delimiter --------------------------------

// The frame of data: data and its CRC-8, COBS-encoded (no zero byte left
// in them: each run of up to 254 non-zero bytes is led by a code byte, one
// more than its length, standing for the zero after it unless the code is
// 0xFF), then the zero byte that ends the frame. The buffer holds the
// worst case of N bytes (docs/bytes.md §7).
pub fn frame<N: usize>(data: [u8; N]) -> [u8; ..N + (N + 1) / 254 + 3] {
    var out: [u8; ..N + (N + 1) / 254 + 3] = []
    var crc: u8 = 0
    var at: usize = 0       // where the open run's code byte goes
    var code: u8 = 1        // one more than the open run's length
    out.push(0)
    for i in 0..N + 1 {
        var b = crc
        if i < N {
            b = data[i]
            crc = crc8_update(crc, b)
        }
        if b == 0 {
            out[at] = code
            at = out.len()
            out.push(0)
            code = 1
        } else {
            out.push(b)
            code = code + 1
            if code == 0xff {
                out[at] = code
                at = out.len()
                out.push(0)
                code = 1
            }
        }
    }
    out[at] = code
    out.push(0)
    out
}

// Frames read from a byte source (doc.pdf: `var framed = bytes.Framed(rx,
// max = 32)`, then `await framed.next()`): next() resynchronises on the
// zero delimiter and drops every frame that is not good. The buffer holds
// a frame of up to max bytes and its CRC.
pub struct Frames<R, max: usize> {
    rx: &mut R,
    buf: [u8; ..max + 1],
}

// Frames from rx, each at most max bytes (CRC not counted). A frame
// longer than that is dropped as a bad one.
pub fn Framed<R: UartRx, max: usize>(rx: &mut R) -> Frames<R, max> {
    Frames { rx: rx, buf: [] }
}

// The next good frame's bytes, CRC removed: they stay valid until the
// next call. Bytes up to a zero byte are one frame; a frame is good when
// its COBS coding is whole (no run cut short by the delimiter), it fits
// the buffer, and its CRC-8 checks. Anything else, a lone zero included,
// is dropped, and decoding starts again after its delimiter.
pub async fn next<R: UartRx, max: usize>(f: &mut Frames<R, max>) -> &[u8] {
    loop {
        f.buf.clear()
        var code: u8 = 0    // the open run's code byte; 0 before the first
        var left: u8 = 0    // bytes of the run still to come
        var good = true
        loop {
            let b = await f.rx.read()
            if b == 0 {
                break
            }
            if !good {
                continue
            }
            if left == 0 {
                // A code byte: the zero the last run stood for comes first.
                if code != 0 && code != 0xff && f.buf.push(0).is_none() {
                    good = false
                }
                code = b
                left = b - 1
            } else {
                if f.buf.push(b).is_none() {
                    good = false
                }
                left = left - 1
            }
        }
        let n = f.buf.len()
        if good && left == 0 && n >= 1 && crc8(&f.buf) == 0 {
            return &f.buf[0..n - 1]
        }
    }
}
