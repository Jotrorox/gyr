// mote: stack
// The stack of a program that calls C on an RV32 part (docs/stack.md §13,
// docs/rv32.md §14): each C call is assumed to use its #[stack_bound], else
// [c] stack_bound (1 KB here), and a #[c_callback] fn runs on top of that
// (mote_report, whose array is on its frame). The call stub is a tail
// jump: no frame of its own.
struct Stats c {
    sum: u32,
    count: u32,
    min: u8,
    max: u8,
}

extern "C" {
    fn crc32(data: &[u8]) -> u32
    fn fold(data: &[u8], step: fn(u32, u8) -> u32, acc: u32) -> u32
    #[stack_bound(128)]
    fn report(value: u32) -> u32
    fn bump(counter: ?&mut u32, s: ?&Stats)
}

extern "C" fn crc32_calls() -> u32

#[c_callback]
fn mix(acc: u32, b: u8) -> u32 {
    acc * 31 + b as u32
}

#[c_callback]
fn mote_report(code: u32, value: u32) -> u32 {
    let t: [u32; 4] = [code, value, code ^ value, 7]
    t[(value & 3) as usize]
}

fn main() -> never {
    let s: [u8; 3] = [1, 2, 3]
    var n = crc32(&s) + fold(&s, mix, 0) + report(1) + crc32_calls()
    bump(Some(&mut n), None)
    loop {}
}
