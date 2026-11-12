// mote: size --stacks
// Two arrays live and growing at once land on two stacks (docs/stacks.md
// §3): 'evens' is pushed while 'odds', declared after it, is in scope, so
// on one stack 'odds' would sit on top of it. Each loop has a constant
// trip count, so both stacks are proven.
fn main() {
    var evens: [u16; >..] = []
    var odds: [u16; >..] = []
    for i in 0..20 {
        if i % 2 == 0 { evens.push(i) } else { odds.push(i) }
    }
    assert(evens.len() == 10)
    assert(odds.len() == 10)
    assert(evens[9] == 18)
    assert(odds[9] == 19)
}
