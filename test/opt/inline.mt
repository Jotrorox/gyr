// mote: ir -v
// pass inline (docs/passes.md §9): `make` (an sret result) and `first`
// (a byval argument) have one call each and are copied into main; the
// Pair slots become scalars (`-v`: 2 slots, 4 registers), and the copies
// between them go, so `first(make(x))` is `x + (x + 1)`; `tiny` is small
// and copied into both its calls (`tiny(2)` folds to 5); `looping` has a
// loop and two calls, `fact` calls itself: both stay functions.
struct Pair { a: u8, b: u8 }

static var out: u8 = 0

fn make(x: u8) -> Pair { Pair { a: x, b: x +% 1 } }

fn first(p: Pair) -> u8 { p.a +% p.b }

fn tiny(x: u8) -> u8 { x +% 3 }

fn looping(n: u8) -> u8 {
    var s: u8 = 0
    var i: u8 = 0
    while i < n {
        s = s +% i
        i = i +% 1
    }
    s
}

#[recursive(max_depth = 16)]   // mote stack needs the bound (docs/stack.md §2)
fn fact(n: u8) -> u8 {
    if n < 2 { 1 } else { n *% fact(n - 1) }
}

fn main() {
    let p = make(out)
    out = first(p) +% tiny(out) +% tiny(2)
    out = out +% looping(out) +% looping(3) +% fact(out)
}
