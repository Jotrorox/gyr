// mote: size --target attiny85
// A framed stream with one byte corrupted (docs/bytes.md §7): six
// Samples and a marker (Sample 99), each bytes.frame(s.to_bytes()), one
// after another, as doc.pdf's beacon writes them; then one byte inside
// the third frame is changed.
// The bridge's reader of doc.pdf runs on the micro executor: bytes.Framed
// over the stream, `await framed.next()`, bytes.from_bytes<Sample> on each
// frame. Every frame but the corrupted one arrives, the one after it
// included: Framed drops the frame whose CRC fails and resynchronises on
// its delimiter. stream.run.sim reads the sequence numbers that arrived:
// 0, 1, 3, 4, 5, and `done`.
use std.bytes

struct Sample wire { seq: u16, temp: q<8, 8>, node: [u8; ..8] }

// The serial line: a byte source over the stream (hal.traits.UartRx).
// A real one waits for a byte; this one has them all.
struct Line { data: [u8; ..112], pos: usize }

async fn read(l: &mut Line) -> u8 {
    if l.pos >= l.data.len() { return 0 }
    let b = l.data[l.pos]
    l.pos = l.pos + 1
    b
}

static var got: [u16; ..6] = []
static var done: bool = false

async fn reader(line: &mut Line) {
    var framed = bytes.Framed(line, max = 32)
    loop {
        if let Ok(s) = bytes.from_bytes<Sample>(await framed.next()) {
            if s.seq == 99 { break }
            got.push(s.seq)
        }
    }
    done = true
}

async fn main() {
    var line = Line { data: [], pos: 0 }
    for seq in 0..7 {
        let s = Sample { seq: if seq == 6 { 99 } else { seq as u16 }, temp: 21.5, node: "c6-roof" }
        for b in bytes.frame(s.to_bytes()) { line.data.push(b) }
    }
    // Each frame is 16 bytes: a code byte, 13 bytes, the CRC, the zero.
    // Byte 5 of the third frame is the low byte of its temperature.
    line.data[2 * 16 + 5] = line.data[2 * 16 + 5] ^ 0x40
    await reader(&mut line)
}
