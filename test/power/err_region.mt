// mote: check --target esp32c3
// `in R` of a static names a region of MEMORY or a memory space
// (docs/power.md §4).
static var A: u32 in nowhere = 0   // error@+0: 'A' is in nowhere, which is no region of the esp32c3's MEMORY (a static's `in` names flash, ram, eeprom, mapped or a region)

fn main() -> never {
    A += 1
    loop {}
}
