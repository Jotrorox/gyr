// mote: build --asm
// Holes punched at loops (docs/x64.md §4), with opt = "speed": in `mix`
// the six sums and the slice's pair are live through the inner loop over
// `w`, which neither reads nor writes them, while the inner loop needs
// its own seven values (the five pointers into the rows, the index and
// the bound). The loop and the blocks before it that do not touch them
// are a hole in their intervals: they are stored to their slots where
// they are written and loaded back on the edges out of the loop (the pads
// after the function's blocks), and the inner loop runs in registers.
// Also: no frame pointer, rbp a callee-saved register like the others
// (§3), and `1 + x` selected as `x + 1`.
use hal.host.{exit}

fn mix(a: &[u32], w: &mut [u32; 64], n: usize) -> u32 {
    var s0: u32 = 1
    var s1: u32 = 2
    var s2: u32 = 3
    var s3: u32 = 4
    var s4: u32 = 5
    var s5: u32 = 6
    var y: usize = 0
    while y < n {
        s0 = s0 +% a[y]
        s1 = s1 ^ (s0 << 3)
        s2 = s2 +% (s1 >> 2)
        let r0 = (y * 7) % 32
        let r1 = (y * 5) % 32
        let r2 = (y * 3) % 32
        let r3 = (y * 11) % 32
        let r4 = (y * 13) % 32
        var x: usize = 0
        while x < 32 {
            w[x] = w[x] +% w[r0] +% w[r1 + x] +% w[r2] +% w[r3] +% w[r4 + x]
            x += 1
        }
        s3 = s3 +% s2
        s4 = 1 +% s4 *% 3
        s5 = s5 ^ s4
        y += 1
    }
    s0 +% s1 +% s2 +% s3 +% s4 +% s5
}

fn main() {
    var a: [u32; 16] = [0; 16]
    for i in 0..16 { a[i] = (i * 37) as u32 }
    var w: [u32; 64] = [0; 64]
    for i in 0..64 { w[i] = i as u32 }
    let r = mix(&a, &mut w, 16)
    exit((r +% w[3]) as i32 & 127)
}
