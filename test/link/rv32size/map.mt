// mote: build --map -o /dev/null --strip
// The link map of a program's C objects on an RV32 part (docs/link.md §8,
// docs/rv32.md §14): the archives with their hashes, the three regions
// where the RV32 backend put them
// (flash after the flash statics, data and bss at the ends of .data and
// .bss), each object's sections, and every global symbol by name,
// mote_report given by the Mote image.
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
    code + value
}

fn main() -> never {
    let s: [u8; 3] = [1, 2, 3]
    var n = crc32(&s) + fold(&s, mix, 0) + report(1) + crc32_calls()
    bump(Some(&mut n), None)
    loop {}
}
