// mote: check --host linux-aarch64
// #[link_name] on an extern block binds every function in it to the one
// symbol (docs/cabi.md §4.1): each a signature of the same C function.

#[link_name("syscall")]
extern "C" {
    fn sys1(n: i64, a: i64) -> i64
    fn sys3(n: i64, a: i64, b: usize, c: usize) -> i64
}

fn main() -> u8 {
    let _ = sys1(39, 0)
    let _ = sys3(64, 1, 0, 0)
    0
}
