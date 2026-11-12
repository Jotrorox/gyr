// mote: build --sim --asm --target rp2040
// An if-else chain that writes one register of a block by an index
// (docs/thumb.md §6.4): `if i == 0 { PADS_BANK0_GPIO0 = w } else if i ==
// 1 ...`, each arm one store of the same value, the registers 4 bytes
// apart, is one range check and an indexed store (`cmp ; bhs ; lsls ;
// str rv, [base, ri]`), the chain's other blocks without code (the
// RP2350's is the same; std's PIO program load is such a chain of 32).
// Here it sits in a counted loop that runs at least once, whose test
// went to the bottom (§6.1): i = 4 takes the chain's else, so GPIO4
// keeps its value. switch.run.sim and switch_v8m.run.sim (the RP2350)
// read the pads back.
use hal.gpio

static var got: [u32; 5] = [0, 0, 0, 0, 0]

fn pad(i: u32, w: u32) {
    if i == 0 {
        PADS_BANK0_GPIO0 = w
    } else if i == 1 {
        PADS_BANK0_GPIO1 = w
    } else if i == 2 {
        PADS_BANK0_GPIO2 = w
    } else if i == 3 {
        PADS_BANK0_GPIO3 = w
    }
}

fn main() {
    gpio.banks_on()
    let before = PADS_BANK0_GPIO4 as u32
    for i in 0..5 {
        pad(i, 0x40 + i)
    }
    got[0] = PADS_BANK0_GPIO0 as u32
    got[1] = PADS_BANK0_GPIO1 as u32
    got[2] = PADS_BANK0_GPIO2 as u32
    got[3] = PADS_BANK0_GPIO3 as u32
    got[4] = PADS_BANK0_GPIO4 as u32 -% before
}
