// mote: ir --verify --after speed
// Loop versioning (docs/host.md §17, docs/simd.md §12.3): the counted
// loop over x has three bounds checks of indices affine in x (x - 1, x,
// x + 1) and a sum's overflow check. The stage vectorize copies it once
// without all four behind its guard (the indices at the first and the
// last x, the trips below 2^31 and the sum's start within what that many
// steps of [-255, 255] leave); pass_version then finds nothing in the
// copy to guard again. The second loop, whose body branches, is the
// vectoriser's to leave and pass_version's to copy: its guards in i64,
// the largest index below the length, the trips, the sum's start. Any
// guard that fails takes the loop as it was.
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

fn odd(src: &[u8; >..], n: u32) -> i32 {
    var t: i32 = 0
    for x in 0..n {
        var d = src[x] as i32
        if d > 100 { d = 100 - d }
        t += d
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
    (smooth(&a, &mut b, N, 0) + odd(&a, N) as i64) as u8
}
