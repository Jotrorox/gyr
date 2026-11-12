// mote: ir --after lower --verify
// Pool(T, N, gen) in the IR (docs/bytes.md §5.2, docs/ir.md §2): the
// generation bytes follow the slots (at +12 after 4 three-byte slots,
// then the length at +16), a link is a u16 cast from and to its integer (the slot in the
// low byte, the generation in the high one, shr 8). push appends while
// len < N, else loops over the generations for an even (free) one, else
// traps bounds; the slot's generation becomes (g + 1) | 1. A dereference
// (pool[l]) checks the slot against the length (check_lt) and compares
// its generation with the link's (eq, cbr, trap stale); free does both,
// then adds 1. The ? form's tag is no get_tag: it is 1 only when the slot
// is below the length (in bytes: slot - 1 < len, null wrapping to 255) and
// of the link's generation.
struct Cell { v: u8, next: ?&<u8 in pool> Cell }
static pool: Pool(Cell, 4, gen) = Pool.new()

fn add(v: u8) -> &<u8 in pool> Cell { pool.push(Cell { v: v }) }

fn read(l: &<u8 in pool> Cell) -> u8 { pool[l].v }

fn drop(l: &<u8 in pool> Cell) { pool.free(l) }

fn live(o: ?&<u8 in pool> Cell) -> bool { o.is_some() }

fn main() -> u8 {
    let a = add(1)
    let o = Some(a)
    drop(a)
    if live(o) { read(a) } else { 0 }
}
