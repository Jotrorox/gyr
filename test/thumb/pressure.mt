// mote: build --target rp2040 --sim --asm
// Register pressure (docs/thumb.md §5, §6.4): main keeps six values live
// across the generational pools' checks, so the fused check_add of two
// i16 values at the end finds both operands and its result spilled and
// only the two scratch registers free. The operands' scratch registers
// are released once read, so the range test after the adds (sxth ; cmp)
// gets one of them back (before, the backend ran out of scratch
// registers here: `no scratch register`). pressure.run.sim runs it.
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
