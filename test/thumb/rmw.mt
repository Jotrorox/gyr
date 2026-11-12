// mote: build --target rp2040 --asm --sim
// field_rmw (docs/thumb.md §6.4): a register with atomic aliases takes a
// constant field write as a store to its clear alias and one to its set
// alias, no read (IO_BANK0_GPIO25_CTRL.funcsel = 5: clear 0x1a, set 0x05;
// a one-bit field: one store), a value computed at run time is stored to
// the set alias and its complement within the field to the clear alias.
// The core's own registers have no aliases: a field write reads, masks
// (bics of the field: SYST_CSR's other bits are rw or ro), merges and
// writes; NVIC_IPR0's field at bits 14-15 likewise; a register whose
// fields are all written needs no read. rmw.run.sim reads them back.
static var prio: u32 = 2
static var fsel: u32 = 5
static var got: u32 = 0

fn main() {
    RESETS_RESET.io_bank0 = 0
    while RESETS_RESET_DONE.io_bank0 == 0 {}
    IO_BANK0_GPIO25_CTRL.funcsel = 5
    IO_BANK0_GPIO24_CTRL.funcsel = fsel
    IO_BANK0_GPIO24_CTRL.outover = 3
    SYST_RVR.reload = 1000
    SYST_CSR.clksource = 1
    NVIC_IPR0.ip_1 = prio
    NVIC_IPR0.ip_0 = 1
    got = IO_BANK0_GPIO25_CTRL +% IO_BANK0_GPIO24_CTRL +% SYST_CSR +% NVIC_IPR0 +% SYST_RVR
}
