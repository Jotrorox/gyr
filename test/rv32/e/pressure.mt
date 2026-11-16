// mote: build --sim --asm
// test/thumb/pressure.mt on the RV32E test part (docs/rv32.md §5): with
// a0-a5, s0 and s1 the only registers values live in, main keeps six
// values live across the pools' checks and spills; pressure.run.sim runs it.
struct Node { key: i16, near: ?&<u8 in hot> Node, far: ?&<u8 in cold> Node }
static hot: Pool(Node, 8, gen) = Pool.new()
static warm: Pool(Node, 8, gen) = Pool.new()
static cold: Pool(Node, 8) = Pool.new()
static var out: i16 = 0

fn main() {
    let c = cold.push(Node { key: 1 })
    let h = hot.push(Node { key: 2 })
    let w = warm.push(Node { key: 3 })
    hot[h].near = Some(h)
    hot[h].far = Some(c)
    warm.free(w)
    out = hot[h].key + cold[c].key
}
