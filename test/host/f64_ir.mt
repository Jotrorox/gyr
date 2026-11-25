// mote: ir --std ../../std --host linux-aarch64 --verify
// On a 64-bit host, usize is 64 bits and f64 lowers and verifies cleanly.
static var IN_A: f64 = 1.25
static var IN_B: f64 = 2.75
static var IN_N: usize = 42
static var OUT: f64 = 0.0

fn mix(a: f64, b: f64, n: usize) -> f64 {
    let f = n as f64
    let g = (a + b) * 0.5
    let s = g as f32
    f + (s as f64)
}

fn main() {
    OUT = mix(IN_A, IN_B, IN_N)
}
