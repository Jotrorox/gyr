// mote: size --stacks
// Arrays in sibling scopes are never live at once (docs/stacks.md §3.2):
// 'a' is gone when 'b' is declared, so both use the bytes of one stack,
// and its high-water mark is the larger of the two (8 + 2), not their sum.
fn main() {
    var total: u16 = 0
    {
        var a: [u16; >..] = []
        for i in 0..4 { a.push(i) }
        for x in a { total += x }
    }
    {
        var b: [u8; >..] = []
        for i in 0..3 { b.push(i) }
        for x in b { total += x as u16 }
    }
    if total > 5 {
        var c: [u8; >..] = [1, 2]
        total += c.len() as u16
    } else {
        var d: [u16; >..] = [1]
        total += d.len() as u16
    }
    assert(total == 11)
}
