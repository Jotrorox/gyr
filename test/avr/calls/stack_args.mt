// mote: build --target attiny85 --asm
// Arguments past the 18 bytes of registers go on the stack, as avr-gcc
// passes them (docs/avr.md §5): x and y fill r25..r10, z does not fit
// the two registers left, so z and every argument after it are pushed by
// the caller, last byte first, so that z's low byte lies right above the
// return address; the caller pops them after the call (its record says
// how many bytes, for mote stack). The callee reads them through X from
// Y + its frame + its pushes + 3. stack_args.run.sim checks the result.
static var a: u64 = 0x0102030405060708
static var b: u32 = 0x11223344
static var r: u64 = 0

fn wide(x: u64, y: u64, z: u32, w: u8) -> u64 { x +% y +% (z as u64) +% (w as u64) }

fn main() -> never {
    r = wide(a, 16, b, 0x55)
    loop {}
}
