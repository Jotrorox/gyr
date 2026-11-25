// mote: ir --host linux-aarch64 --after lower
// A format call's usize and isize arguments on a 64-bit host go through
// add_u64 and add_i64, cast to u64 and i64 (docs/fmt.md §9): they once went
// to add_u64 uncast, which takes a u64 and refused the usize (std/fmt/tests
// and std.http on a host).
use std.fmt

fn main() -> u8 {
    var b: [u8; 32] = [0; 32]
    let n: usize = 1000
    let k: isize = -1
    match fmt.write(&mut b, "{} {}", n, k) {
        Ok(len) => len as u8,
        Err(_) => 0,
    }
}
