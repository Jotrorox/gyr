// mote: ir --verify --after speed
// Loop versioning (docs/host.md §17, pass_version): the counted loop over
// x has three bounds checks of indices affine in x (x - 1, x, x + 1: each
// link exact, docs/passes.md §5) and a sum's overflow check. It is copied
// without them behind guards in i64: the largest index, at x = n - 2,
// below each length, the trips (n - 1 - 1) at most 2^31, and the sum's
// start within what that many steps of [-255, 255] leave. Any guard that
// fails takes the loop as it was.
static var N: u32 = 6

fn smooth(src: &[u8; >..], dst: &mut [i16; >..], n: u32, start: i64) -> i64 {
    var t = start
    for x in 1..n - 1 {
        let d = src[x + 1] as i16 - src[x - 1] as i16
        dst[x] = d
        t += d as i64
    }
    t
}

fn main() -> u8 {
    var a: [u8; >..] = []
    var b: [i16; >..] = []
    for i in 0..N {
        a.push((i * 7) as u8)
        b.push(0)
    }
    smooth(&a, &mut b, N, 0) as u8
}
