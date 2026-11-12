// mote: flash --target rp2040 --dry-run --programmer cmsis-dap --probe /dev/hidraw7
// mote flash through a CMSIS-DAP probe (docs/flash.md §10.7): the image
// built for the part and read back as UF2 blocks, then the plan the probe
// would carry out, opening nothing: the SWD identity checked first (the
// RP2040's multidrop TARGETSEL, DPIDR, TARGETID, the CPUID part and the
// boot ROM's magic), the boot ROM's functions through a trampoline in SRAM,
// the sectors compared, erased and programmed, read back, and a reset.
fn main() -> never {
    SIO_GPIO_OE_SET = 1 << 25
    loop {
        SIO_GPIO_OUT_XOR = 1 << 25
        100.us().spin()
    }
}
