// mote: sim --target rp2350 --until 200ms
// The crystal's start-up on the RP2350 (docs/sim_rp2.md §4, docs/hw.md
// §15.4): the XOSC block states it, `settle` 3000 µs ("of the order of a
// few milliseconds", datasheet §8.2.3), and an enable whose STARTUP.delay
// expires sooner is refused, since STATUS_STABLE is the delay's timer and
// not the crystal's. This program puts the clocks on the ring oscillator,
// stops the crystal and starts it again with the manifest's old delay, 47
// (1 ms), on which clock_init hung at random on a Pico 2: the simulator
// stops at that enable. The startup's own (64 × 47) passes.
fn main() -> never {
    CLOCKS_CLK_SYS_CTRL = 0              // clk_sys from clk_ref
    while CLOCKS_CLK_SYS_SELECTED != 1 {}
    CLOCKS_CLK_REF_CTRL = 0              // clk_ref from the ring oscillator
    while CLOCKS_CLK_REF_SELECTED != 1 {}
    XOSC_CTRL = 0xD1E << 12 | 0xAA0      // the crystal off
    while XOSC_STATUS.stable == 1 {}
    XOSC_STARTUP = 47
    XOSC_CTRL = 0xFAB << 12 | 0xAA0      // on, 1 ms
    while XOSC_STATUS.stable == 0 {}
    loop {}
}
