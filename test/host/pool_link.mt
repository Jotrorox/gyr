// mote: build --host linux-aarch64 --asm
// A pool link (&<u8 in items> Item) is its slot number, one byte, not an
// address: its store is a strb, and Option's None (0) is a byte too. The
// AArch64 backend once stored and tested both as eight bytes, which wrote
// over the pool's len (std/collections/tests on a host).
struct Item { v: u8, next: ?&<u8 in items> Item }
static items: Pool(Item, 4) = Pool.new()

fn main() -> u8 {
    let a = items.push(Item { v: 1 })
    let b = items.push(Item { v: 2 })
    items[a].next = Some(b)
    if items[a].next.is_none() { return 9 }
    items.len as u8
}
