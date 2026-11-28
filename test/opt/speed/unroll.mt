// mote: ir --verify --after speed
// Loops of a constant count copied out (docs/host.md §17, before step 0,
// pass_unroll): the dot product's three iterations, each reading its
// counter as an immediate, so its elements are at constant indices and
// their checks go; a temporary has a register of its own in each copy.
// The loop whose count comes from a static stays a loop. A recursive
// function's own calls get its body once (docs/passes.md §9, step 1b):
// depth's two calls of itself are its body, whose calls stay calls.
static var N: u32 = 5

fn dot3(a: &[i32; 3], b: &[i32; 3]) -> i32 {
    var s: i32 = 0
    for k in 0..3 { s = s +% a[k] *% b[k] }
    s
}

#[recursive(max_depth = 8)]
fn depth(n: u32) -> u32 {
    if n == 0 { return 1 }
    depth(n - 1) +% depth(n / 2)
}

fn main() -> u8 {
    let a: [i32; 3] = [1, 2, 3]
    let b: [i32; 3] = [4, 5, 6]
    var t: i32 = 0
    for i in 0..N { t = t +% i as i32 }
    (dot3(&a, &b) +% t +% depth(N) as i32) as u8
}
