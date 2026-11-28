// mote: ir --verify --after speed
// A push loop whose only check is in a branch that does not run every
// iteration (docs/host.md §17, pass_promote): the data stack's top and
// the length are carried in registers and stored once on the way out, and
// before that check too, so memory is what it was wherever the loop could
// trap.
static var N: u32 = 100

fn main() -> u8 {
    var items: [u32; >..] = []
    var marks: [u32; >..] = []
    for i in 0..N {
        items.push(i *% 3)
        if i % 8 == 0 { marks.push(items[i]) }
    }
    (items.len() + marks.len()) as u8
}
