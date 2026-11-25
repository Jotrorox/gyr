// mote: build --host linux-aarch64 --asm
// A call whose aggregate result (two bytes, returned in x0) nothing reads
// afterwards still stores it through its slot's address after the call:
// that address crosses the call, so it lives in a callee-saved register
// (x19 here), not in x0, which the call's argument and result overwrite.
// The AArch64 backend once gave it x0 and stored the result at the address
// 2 (test/calls/ok_rfrom_recursive.mt faulted in the native corpus).
enum E { Bottom }

fn half(d: u8) -> Result<u8, E> {
    if d % 2 == 0 { Ok(d / 2) } else { Err(E.Bottom) }
}

fn main() {
    let a = half(2)
    let b = half(3)
}
