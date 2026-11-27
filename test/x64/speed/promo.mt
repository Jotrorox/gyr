// mote: build --asm
// Spilled values kept in registers through a loop (docs/x64.md §4), with
// opt = "speed": in `feed` the inner loop of `stir` needs every register,
// so the slice, the index and the buffer's address are spilled; the blocks
// of the outer loop that run once per byte keep them in registers that
// nothing holds there, loaded on the way in (and again after the inner
// loop), written through to their slots. Also (§5): the static `fills`
// read and written rip-relative, the store of the buffer's length and its
// load right after it one move, a slice's length compared in place, and
// a zero fill 8 bytes at a time.
use hal.host.{exit}

static var fills: u32 = 0

fn stir(st: &mut [u32; 8], buf: &[u8; 16]) {
    var a = st[0]
    var b = st[1]
    var c = st[2]
    var d = st[3]
    var e = st[4]
    var f = st[5]
    var g = st[6]
    var h = st[7]
    for i in 0..16 {
        let t = h +% (e ^ f) +% (buf[i] as u32) +% (a & b)
        h = g
        g = f
        f = e
        e = d +% t
        d = c
        c = b
        b = a
        a = t +% (c | d)
    }
    st[0] = st[0] +% a
    st[1] = st[1] +% b
    st[2] = st[2] +% c
    st[3] = st[3] +% d
    st[4] = st[4] +% e
    st[5] = st[5] +% f
    st[6] = st[6] +% g
    st[7] = st[7] +% h
}

fn feed(st: &mut [u32; 8], buf: &mut [u8; 16], data: &[u8]) {
    var fill: u8 = 0
    for x in data {
        buf[fill & 15] = x
        fill = (fill & 15) + 1
        if fill == 16 {
            stir(st, buf)
            fills = fills +% 1
            fill = 0
        }
    }
}

fn main() {
    var st: [u32; 8] = [1, 2, 3, 4, 5, 6, 7, 8]
    var buf: [u8; 16] = [0; 16]
    var data: [u8; >..] = []
    for i in 0..100 { data.push(i as u8) }
    feed(&mut st, &mut buf, &data)
    exit(if st[0] == 0 || fills != 6 { 1 } else { 0 })
}
