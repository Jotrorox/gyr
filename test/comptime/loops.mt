// mote: check --comptime
// Values that outlive the loop iteration that made them: each iteration's
// memory is reclaimed when it ends, so these must have been copied out.
struct Acc { total: u32, last: [u8; 2] }

fn first_square_over(n: u32) -> [u32; 2] {
    var i: u32 = 0
    loop {
        i += 1
        if i * i > n { break [i, i * i] }
    }
}

fn find(xs: &[u8], want: u8) -> Option<usize> {
    var i: usize = 0
    while i < xs.len() {
        if xs[i] == want { return Some(i) }
        i += 1
    }
    None
}

fn pair(a: [u32; 2], b: [u32; 2]) -> u32 { a[1] + b[1] }

fn fill() -> [u8; ..8] {
    var out: [u8; ..8] = []
    for i in 0..4 {
        for j in 0..2 {
            out.push((i * 2 + j) as u8)
        }
    }
    out
}

fn accumulate() -> Acc {
    var acc = Acc { total: 0, last: [0, 0] }
    for i in 0..10 {
        let pair = [i as u8, (i * i) as u8]
        acc.total += i as u32
        acc.last = pair
    }
    acc
}

// Recursion with a loop at every level nests deeper than the 32 scratch
// levels; the deepest are shared.
fn deep(n: u32) -> u32 {
    var s: u32 = 0
    for k in 0..3 {
        if k == 1 { break }
        s += if n == 0 { 1 } else { deep(n - 1) + 1 }
    }
    s
}

const SQUARE: [u32; 2] = first_square_over(50)
const FOUND: Option<usize> = find(&[4, 7, 9], 9)
const BOTH: u32 = pair(first_square_over(10), first_square_over(30))
const FILLED: [u8; ..8] = fill()
const ACC: Acc = accumulate()
const DEEP: u32 = deep(40)
