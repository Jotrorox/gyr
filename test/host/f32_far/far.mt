// mote: check
// An f32 constant stored through a pointer the allocator spilled, in a
// frame past 32 KB: the AArch64 backend made the constant's bits in x16,
// where the address it had just reloaded was (a store to 0x3c83126f, the
// bits of 0.016). The native corpus runs it on every host
// (test/host_corpus.sh); it must return 0.
struct Frame c {
    dt: f32,
    pad: f32,
    g: [f32; 2],
    count: u32,
}

fn touch(big: &mut [u32; 9000], k: usize) -> u32 {
    big[k] = big[k] + 1
    big[k]
}

fn main() -> u8 {
    var big: [u32; 9000] = [0; 9000]
    var frames: [Frame; 4] = [Frame { dt: 0.0, pad: 0.0, g: [0.0, 0.0], count: 0 }; 4]
    var sum: u32 = 0
    // values live across the loop's calls, so that its pointers spill
    var v: [u32; 24] = [0; 24]
    for j in 0..24 {
        v[j] = touch(&mut big, j + 200)
    }
    let a0 = v[0]
    let a1 = v[1]
    let a2 = v[2]
    let a3 = v[3]
    let a4 = v[4]
    let a5 = v[5]
    let a6 = v[6]
    let a7 = v[7]
    let a8 = v[8]
    let a9 = v[9]
    let a10 = v[10]
    let a11 = v[11]
    let a12 = v[12]
    let a13 = v[13]
    let a14 = v[14]
    let a15 = v[15]
    for i in 0..4 {
        let f = &mut frames[i]
        sum += touch(&mut big, i) + a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7
        sum += touch(&mut big, i + 100) + a8 + a9 + a10 + a11 + a12 + a13 + a14 + a15
        sum += touch(&mut big, i + 300) + a0 * a8 + a1 * a9 + a2 * a10 + a3 * a11
        f.dt = 0.016
        f.g[1] = -9.8
        f.count = sum
    }
    let rest = a8 + a9 + a10 + a11 + a12 + a13 + a14 + a15
    if frames[3].dt == 0.016 && frames[2].g[1] == -9.8 && rest == 8 { 0 } else { 1 }
}
