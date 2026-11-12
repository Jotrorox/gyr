// mote: size --stacks
// Pushing onto the array a loop walks (docs/stacks.md §2): the loop takes
// the length once, before the first element, and memory never moves, so
// the elements it reads stay where they are while the array grows behind
// them. The count cannot bound an array that grows in a loop over itself:
// 'base' is unbounded, and so is 'squares', which a loop over base fills.
fn main() {
    var base: [u16; >..] = [1, 2, 3]
    for x in base { base.push(x * 10) }
    assert(base.len() == 6)
    assert(base[5] == 30)
    var squares: [u16; >..] = []
    for x in base { squares.push(x * x) }
    assert(squares.len() == 6)
    assert(squares[3] == 100)
}
