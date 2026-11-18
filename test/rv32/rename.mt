// mote: build --target rv32full --sim --asm
// The scratch registers renamed into the compressed set (docs/rv32.md
// §6.12): a register no instruction names is not free when it holds a
// value all the same. relay's x arrives in a0 and goes to sink in a0, so
// no instruction of relay names a0, and t2, its io store's address
// register, must not become a0: it takes a1 (c.sw a4, 0x70(a1)).
// sink and relay each have a loop and more than one call, so neither is
// copied into its callers. rename.run.sim checks what sink counted.
static var seen: u32 = 0

fn sink(x: u32) {
    var i: u32 = 0
    while i < x {
        seen += 1
        i += 1
    }
}

fn relay(x: u32) {
    var k: u32 = 0
    while k < 2 {
        CLOCKS_CLK_RTC_DIV = k << 8
        k += 1
    }
    sink(x)
}

fn main() {
    relay(3)
    relay(4)
    sink(1)
}
