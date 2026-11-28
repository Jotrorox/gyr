// mote: ir --verify --after speed
// A data stack's top where push loops leave (docs/host.md §17,
// pass_topexit): fill's loop writes no top, which is computed from the
// length once on its way out, in a block of its own on the edge from the
// rotated loop (not the edge that runs no iteration, where the top is as
// before); the inner loop of nested's the same at the start of its exit,
// which the outer loop then counts as the top's write, so neither loop
// computes it. some's loop pushes on one path of two: at its exit the top
// may be either, so its writes stay. A push's top and length stored again
// by the next push in the block go (pass_memfwd): a declaration and three
// pushes, one store of each; the call reads both.
static var N: u32 = 100

fn fill(n: u32) -> u32 {
    var xs: [u32; >..] = []
    for k in 0..n { xs.push(k) }
    count(&xs)
}

fn nested(n: u32) -> u32 {
    var xs: [u32; >..] = []
    for i in 0..n {
        for j in 0..i { xs.push(j) }
        xs.push(i)
    }
    count(&xs)
}

fn some(n: u32) -> u32 {
    var xs: [u32; >..] = []
    for k in 0..n {
        if k % 3 == 0 { xs.push(k) }
    }
    count(&xs)
}

fn three(n: u32) -> u32 {
    var xs: [u32; >..] = []
    xs.push(n)
    xs.push(n +% 1)
    xs.push(n +% 2)
    count(&xs)
}

#[noinline]
fn count(xs: &[u32; >..]) -> u32 { xs.len() as u32 }

fn main() -> u8 { (fill(N) + nested(N) + some(N) + three(N)) as u8 }
