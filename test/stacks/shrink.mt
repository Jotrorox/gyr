// mote: size --stacks
// pop and clear on a grow-shrink array (docs/stacks.md §2): they change
// the length only; the top moves back at the next push, or at the end of
// the scope. A pop is a truncation point (docs/roots.md §5): no reference
// into the array lives across it.
fn main() {
    var s: [u16; >..<] = [5, 6, 7]
    assert(s.pop().unwrap_or(0) == 7)
    s.push(8)
    assert(s.len() == 3)
    assert(s[2] == 8)
    s.clear()
    assert(s.is_empty())
    assert(s.pop().is_none())
    for i in 0..4 { s.push(i) }
    assert(s[3] == 3)
}
