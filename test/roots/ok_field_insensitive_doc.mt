// mote: check
// Documented conservatism (docs/roots.md §8) on the accepted side: a
// reference into a fixed array next to a shrinkable one survives a pop of
// the other array, because indexing [T; N] is not interior.
struct Mixed { fixed: [u8; 2], grow: [u8; >..<] }

fn main() -> u8 {
    var m = Mixed { fixed: [1, 2], grow: [] }
    m.grow.push(3)
    let r = &m.fixed[0]
    m.grow.pop()
    r +% 0
}
