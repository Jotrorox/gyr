// Pin interrupts on a Cortex-M part (docs/exec.md §13): pcint.mt's
// interface on the RP2040's bank 0, where every pin interrupts on
// IO_IRQ_BANK0 and can be asked for one edge, either edge (change) or the
// low level (datasheet §2.19.3): enable turns on the pin's bits in
// PROC0_INTEn (four per pin: level low, level high, edge low, edge high)
// for the sense asked, clearing an edge latched before, and the interrupt
// at the NVIC; #[sense] checks the sense against the manifest's
// INTERRUPTS, which says bank 0 senses all four.

use hal.device.Edge
use hal.cpu
use hal.gpio.Input

// The pin's INTE (or INTR) bits for a sense, at the pin's place.
fn bits_of(bit: u8, edge: Edge) -> u32 {
    let b: u32 = if edge == Edge.Low { 1 } else if edge == Edge.Falling { 4 } else if edge == Edge.Rising { 8 } else { 12 }
    b << ((bit & 7) * 4)
}

// The pin's interrupts on (on: true) or off for the bits v of its INTE
// register, the core's own (PROC0_INTEn, or PROC1_INTEn in core 1's program,
// docs/cores.md §2); only the program's code writes it, so the
// read-modify-write needs no critical section (the handler writes INTR
// alone).
fn inte(bit: u8, v: u32, on: bool) {
    match bit >> 3 {
        0 => {
            IO_BANK0_INTR0 = v & 0xCCCC_CCCC
            if cpu.core_number() == 0 {
                if on { IO_BANK0_PROC0_INTE0 = IO_BANK0_PROC0_INTE0 as u32 | v } else { IO_BANK0_PROC0_INTE0 = IO_BANK0_PROC0_INTE0 as u32 & ~v }
            } else {
                if on { IO_BANK0_PROC1_INTE0 = IO_BANK0_PROC1_INTE0 as u32 | v } else { IO_BANK0_PROC1_INTE0 = IO_BANK0_PROC1_INTE0 as u32 & ~v }
            }
        }
        1 => {
            IO_BANK0_INTR1 = v & 0xCCCC_CCCC
            if cpu.core_number() == 0 {
                if on { IO_BANK0_PROC0_INTE1 = IO_BANK0_PROC0_INTE1 as u32 | v } else { IO_BANK0_PROC0_INTE1 = IO_BANK0_PROC0_INTE1 as u32 & ~v }
            } else {
                if on { IO_BANK0_PROC1_INTE1 = IO_BANK0_PROC1_INTE1 as u32 | v } else { IO_BANK0_PROC1_INTE1 = IO_BANK0_PROC1_INTE1 as u32 & ~v }
            }
        }
        2 => {
            IO_BANK0_INTR2 = v & 0xCCCC_CCCC
            if cpu.core_number() == 0 {
                if on { IO_BANK0_PROC0_INTE2 = IO_BANK0_PROC0_INTE2 as u32 | v } else { IO_BANK0_PROC0_INTE2 = IO_BANK0_PROC0_INTE2 as u32 & ~v }
            } else {
                if on { IO_BANK0_PROC1_INTE2 = IO_BANK0_PROC1_INTE2 as u32 | v } else { IO_BANK0_PROC1_INTE2 = IO_BANK0_PROC1_INTE2 as u32 & ~v }
            }
        }
        _ => {
            IO_BANK0_INTR3 = v & 0xCCCC_CCCC
            if cpu.core_number() == 0 {
                if on { IO_BANK0_PROC0_INTE3 = IO_BANK0_PROC0_INTE3 as u32 | v } else { IO_BANK0_PROC0_INTE3 = IO_BANK0_PROC0_INTE3 as u32 & ~v }
            } else {
                if on { IO_BANK0_PROC1_INTE3 = IO_BANK0_PROC1_INTE3 as u32 | v } else { IO_BANK0_PROC1_INTE3 = IO_BANK0_PROC1_INTE3 as u32 & ~v }
            }
        }
    }
}

// The pin's edges (or its low level) raise IO_IRQ_BANK0 (its handler is
// the program's, or pin.edge's on the micro executor).
#[sense(edge, IO_IRQ_BANK0)]
pub fn enable(i: &Input, edge: Edge = change) {
    inte(i.bit, bits_of(i.bit, edge), true)
    NVIC_ISER.io_irq_bank0 = 1
}

// The pin no longer raises IO_IRQ_BANK0.
pub fn disable(i: &Input) { inte(i.bit, 15 << ((i.bit & 7) * 4), false) }
