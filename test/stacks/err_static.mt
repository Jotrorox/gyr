// mote: check
// A static lives for the whole program: a growing one would hold its data
// stack alone, forever (docs/stacks.md §2).
// error@+1: a static cannot be a growing array: 'log' would hold its data stack for the whole program; declare it in main, or use [T; ..N] (docs/stacks.md §2)
static var log: [u8; >..] = []

fn main() {}
