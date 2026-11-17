// mote: check --target esp32c3
// A region that is neither the statics' own nor kept by a reset-on-wake
// sleep (docs/power.md §4).
static var B: u32 in iram = 0   // error@+0: 'B' is in iram; a static lives in the region of the esp32c3's statics (dram) or in one a reset-on-wake sleep keeps (rtc_sram; docs/power.md §4)

fn main() -> never {
    B += 1
    loop {}
}
