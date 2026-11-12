// mote: ir --after mono --verify
// What std.bytes needs of the IR (docs/bytes.md, docs/ir.md §2 and §4):
// v.to_bytes() views the value's address as a [u8; size] (a cast between
// references of one space) and copies it; a relative link field reads as
// its address plus the displacement it holds (casts between a reference
// and usize), null when 0, and a reference stored into it is the
// difference, checked to fit and not be 0; bytes.from_bytes<T> is a
// function the lowering makes for each T, the verifier of docs/bytes.md
// §2; a varint is held as its 32-bit value; a q<8,8> literal is its raw
// bits; a value generic is a constant of its instance.
use std.bytes

enum Mode { Off, On(u8) }
struct Item wire { mode: Mode, next: ?&<u8> Item }
struct Box wire { items: [Item; ..3], ok: bool }

fn image(b: &Box) -> [u8; 11] { b.to_bytes() }

fn chain(b: &mut Box) {
    b.items[0].next = Some(&b.items[1])
}

fn follow(b: &Box) -> bool { b.items[0].next.is_some() }

fn load(data: &[u8]) -> Result<Box, bytes.Error> { bytes.from_bytes<Box>(data) }

fn wide(v: varint) -> u32 { v as u32 }

fn half() -> q<8, 8> { 0.5 }

fn cap<N: usize>(a: [u8; N]) -> usize { N + a.len() }

fn four() -> usize {
    let a: [u8; 4] = [1, 2, 3, 4]
    cap(a)
}
