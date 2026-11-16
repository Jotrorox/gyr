// mote: ir --after lower --verify
// A [T] constant has the length of its value (docs/comptime.md §4): the
// bytes of a file read at compile time are a [u8; N] in flash, N the
// file's size, and the constant is used as any array is — borrowed as a
// slice, indexed, measured. doc.pdf's web server serves its page so:
// `const PAGE: [u8] in flash = comptime io.read_bytes("index.html")`.
const DATA: [u8] = comptime io.read_bytes("assets/data.bin")

fn sum(s: &[u8]) -> u8 {
    var t: u8 = 0
    for b in s { t +%= b }
    t
}

fn all() -> u8 { sum(&DATA) }

fn first() -> u8 { DATA[0] }

fn size() -> usize { DATA.len() }
