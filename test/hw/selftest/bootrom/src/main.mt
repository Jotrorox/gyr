// mote: check
// The boot ROM's leftovers (docs/hw.md §15.2, docs/sim_rp2.md §2.3,
// §14.2): what the RP2350's boot ROM leaves for the image, read before
// anything touches it, which the simulator models and the TRNG and FPU
// fixes rest on (pico-bootrom-rp2350 src/main/arm/arm8_bootrom_rt0.S and
// src/main/arm/varm_boot_path.c; datasheet §12.12.4.1):
//
//   1. CPACR has coprocessor 7's bits (0x0000C000), the redundancy
//      coprocessor its functions use (this program has no f32, so the
//      startup leaves CPACR alone);
//   2. RESETS holds neither the TRNG nor the SHA-256 block (bits 25, 17);
//   3. the TRNG's source is stopped (RND_SOURCE_ENABLE 0);
//   4. its SAMPLE_CNT1 is 0;
//   5. its checks are bypassed (TRNG_DEBUG_CONTROL bits 3..1 set);
//   6. its RNG_ISR is EHR_VALID alone (the ROM asserts so itself);
//   7. the reboot into BOOTSEL 2 s after the start.
use selftest

reg TRNG_RNG_ISR @0x400F0104 : u32 access ro
reg TRNG_RND_SOURCE_ENABLE @0x400F012C : u32 access ro
reg TRNG_SAMPLE_CNT1 @0x400F0130 : u32 access ro
reg TRNG_DEBUG_CONTROL @0x400F0138 : u32 access ro

async fn main() {
    let cp7 = CPACR.cp7
    let trng = RESETS_RESET.trng
    let sha = RESETS_RESET.sha256
    let source = TRNG_RND_SOURCE_ENABLE as u32
    let sample = TRNG_SAMPLE_CNT1 as u32
    let debug = TRNG_DEBUG_CONTROL as u32
    let isr = TRNG_RNG_ISR as u32
    let c = selftest.start()
    await selftest.check(cp7 == 3, 1)
    await selftest.check(trng == 0 && sha == 0, 2)
    await selftest.check(source & 1 == 0, 3)
    await selftest.check(sample == 0, 4)
    await selftest.check(debug & 0xE == 0xE, 5)
    await selftest.check(isr == 1, 6)
    await selftest.pass(&c, 2.s())
}
