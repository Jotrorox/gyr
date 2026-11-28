// mote: build --asm
// Loop depth from natural loops (docs/host.md §17, round 2), with opt =
// "speed": blur's loop goes in lanes behind a chain of guards whose false
// edges run back to the scalar loop; counted as loops (the layout's
// backward branches), they made every block from the first guard to the
// last as deep as the vector loop, and the allocator spilled the vector
// loop's nine row pointers to keep the fallback's values. As natural
// loops, the vector loop is the deepest: its pointers stay in registers
// and step by post-indexed ldp (no ldr or str of sp in it).
use os.stdio

const W: u32 = 64

fn blur(src: &[u8; >..], dst: &mut [u8; >..]) {
    for y in 1..W - 1 {
        for x in 1..W - 1 {
            let i = y * W + x
            let s = src[i - W - 1] as u16 + src[i - W] as u16 * 2 + src[i - W + 1] as u16 +
                src[i - 1] as u16 * 2 + src[i] as u16 * 4 + src[i + 1] as u16 * 2 +
                src[i + W - 1] as u16 + src[i + W] as u16 * 2 + src[i + W + 1] as u16
            dst[i] = (s >> 4) as u8
        }
    }
}

fn main() {
    var a: [u8; >..] = []
    var b: [u8; >..] = []
    for i in 0..W * W {
        a.push((i * 7) as u8)
        b.push(0)
    }
    blur(&a, &mut b)
    blur(&b, &mut a)
    if a[W + 1] == 3 { stdio.out("three\n") }
}
