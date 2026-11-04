// mote: timing --sim --target attiny85 scale
// mote timing FN (doc.pdf: "mote timing fn"): one function's cycles, then
// what they are made of (docs/stack.md §4): the prologue, each block with
// the base cycles of its instructions, the loops with their trip counts,
// and the calls with the callee's cycles.
static var x: u16 = 300
static var out: u16 = 0

fn halve(v: u16) -> u16 { v >> 1 }

fn scale(v: u16) -> u16 {
    var s: u16 = 0
    for i in 0..5 { s = s +% halve(v +% i as u16) }
    s
}

fn main() { out = scale(x) }
