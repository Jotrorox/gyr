// mote: build --asm
// The x86-64 backend's folds and allocation (docs/x64.md §4, §5, §6.6), on
// Linux on x86-64 with opt = "speed": the two shifts and the or of a
// rotate one `rol`; a load read once by an add, xor or sub that operand's
// memory form; a local array's elements at [rsp + disp] with no register
// for its address; a u32 widened to usize in its own register no
// instruction; a result read once by the copy after it computed into the
// copy's register; a loop's head at a multiple of 16; and in `classify`
// the byte read in a chain of compares keeps its register over the arms
// that do not read it (lifetime holes), with rcx, rdx and r10 allocated
// where nothing overwrites them.
use hal.host.{exit}

fn rotl(v: u32, n: u8) -> u32 {
    (v << (n & 31)) | (v >> ((32 -% n) & 31))
}

fn mix(s: &mut [u32; 8]) {
    for _ in 0..4 {
        s[0] = s[0] +% s[1]
        s[3] = rotl(s[3] ^ s[0], 16)
        s[2] = s[2] +% s[3]
        s[1] = rotl(s[1] ^ s[2], 12)
    }
}

fn sum(a: &[u32]) -> u32 {
    var t: u32 = 0
    for v in a { t = t +% v }
    t
}

fn classify(s: &[u8], c: &mut [u32; 4]) {
    var i: usize = 0
    while i < s.len() {
        let b = s[i]
        if b == 32 {
            c[0] += 1
        } else if b == 44 {
            c[1] += 1
        } else if b >= 48 && b <= 57 {
            c[2] += 1
        } else {
            c[3] += 1
        }
        i += 1
    }
}

fn lookup(t: &[u32; 16], k: u32) -> u32 {
    t[(k & 15) as usize]
}

fn main() {
    var s: [u32; 8] = [1, 2, 3, 4, 5, 6, 7, 8]
    mix(&mut s)
    let text: [u8; 12] = "a, 12 b,3  x"
    var c: [u32; 4] = [0; 4]
    classify(&text, &mut c)
    var t: [u32; 16] = [0; 16]
    for i in 0..16 { t[i] = (i as u32) * 3 }
    let r = sum(&s) +% c[0] +% c[1] * 10 +% c[2] * 100 +% c[3] * 1000 +% lookup(&t, 21)
    exit(if r == 0 { 1 } else { 0 })
}
