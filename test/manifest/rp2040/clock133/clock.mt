// mote: check --std ../../../../std --manifest
// [target] clock picks clk_sys; the manifest's PLL_SYS is computed for it
// at comptime (pll_for), and the manifest pass checks that it makes it.
fn main() {}
