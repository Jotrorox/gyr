// mote: check
// A Pool(T, N, gen) is indexed by a slot number from 1 or by one of its
// links, and its slots are written through either (docs/bytes.md §5.2);
// len is the slots pushed into, freed or not.
struct Cell { a: u8, b: u16 }
static cells: Pool(Cell, 20, gen) = Pool.new()

fn main() -> usize {
    let l = cells.push(Cell { a: 1, b: 2 })
    cells[l].b = 300
    cells[1].a = cells[l].a + 1
    let r: &mut Cell = &mut cells[l]
    r.b = r.b + 1
    cells.len
}
