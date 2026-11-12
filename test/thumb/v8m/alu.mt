// mote: build --sim --asm
// Thumb-2 selection on the Cortex-M33 (docs/thumb.md §6.10): constants by
// one MOV.W or MVN.W of a modified immediate or by MOVW (else from the
// literal pool), 32-bit division by SDIV and UDIV with the remainder by
// MLS, a bool from a comparison by ITE. alu.run.sim checks the results.
static var out: [u32; 8] = [0; 8]
static var flags: [bool; 2] = [false; 2]
static var a: i32 = -1000
static var b: u32 = 77777

fn consts() {
    out[0] = 0x00ff00ff
    out[1] = 0xffffff00
    out[2] = 4660
    out[3] = 0x12345678
}

fn divs(x: i32, y: u32) {
    out[4] = (x / 7) as u32
    out[5] = (x % 7) as u32
    out[6] = y / 10
    out[7] = y % 10
}

fn less(x: i32, y: i32) -> bool { x < y }

fn main() {
    consts()
    divs(a, b)
    flags[0] = less(a, 3)
    flags[1] = less(3, a)
}
