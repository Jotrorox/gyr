// pin.edge on a Cortex-M part (docs/exec.md §13): IO_IRQ_BANK0's handler
// (each core's, reading its own PROCn_INTS: docs/cores.md §2)
// acknowledges the edges of bank 0 that interrupted (their INTR bits are
// write-1-to-clear) and records a change in the executor's events; the
// waiting task sees it in the next round. A level interrupt (Edge.Low)
// keeps interrupting while the pin is low, as on AVR. This module binds
// IO_IRQ_BANK0 only when a program uses it, through pin.edge.

use exec.event
use hal.cpu

// The full executor's waker slot of each pin of bank 0 (docs/exec.md
// §14.5), indexed by the pin's number (32 of them, so `bit & 31` needs no
// bounds check).
pub static EDGES: [Atomic<u8>; 32] = [Atomic.new(0); 32]

// Each core's program binds its own handler: each reads and acknowledges
// what its own PROCn_INTS shows (docs/cores.md §2).
pub const PER_CORE: bool = true

#[isr(IO_IRQ_BANK0)]
fn changed() {
    if event.exec_full() {
        // Each pin that interrupted wakes its own waiter.
        let s0 = if cpu.core_number() == 0 { IO_BANK0_PROC0_INTS0 as u32 } else { IO_BANK0_PROC1_INTS0 as u32 }
        IO_BANK0_INTR0 = s0
        fire8(0, s0)
        let s1 = if cpu.core_number() == 0 { IO_BANK0_PROC0_INTS1 as u32 } else { IO_BANK0_PROC1_INTS1 as u32 }
        IO_BANK0_INTR1 = s1
        fire8(8, s1)
        let s2 = if cpu.core_number() == 0 { IO_BANK0_PROC0_INTS2 as u32 } else { IO_BANK0_PROC1_INTS2 as u32 }
        IO_BANK0_INTR2 = s2
        fire8(16, s2)
        let s3 = if cpu.core_number() == 0 { IO_BANK0_PROC0_INTS3 as u32 } else { IO_BANK0_PROC1_INTS3 as u32 }
        IO_BANK0_INTR3 = s3
        fire8(24, s3)
        return
    }
    IO_BANK0_INTR0 = if cpu.core_number() == 0 { IO_BANK0_PROC0_INTS0 as u32 } else { IO_BANK0_PROC1_INTS0 as u32 }
    IO_BANK0_INTR1 = if cpu.core_number() == 0 { IO_BANK0_PROC0_INTS1 as u32 } else { IO_BANK0_PROC1_INTS1 as u32 }
    IO_BANK0_INTR2 = if cpu.core_number() == 0 { IO_BANK0_PROC0_INTS2 as u32 } else { IO_BANK0_PROC1_INTS2 as u32 }
    IO_BANK0_INTR3 = if cpu.core_number() == 0 { IO_BANK0_PROC0_INTS3 as u32 } else { IO_BANK0_PROC1_INTS3 as u32 }
    event.change()
}

// The waiters of the eight pins from first whose four bits in s (one
// INTS register) are not all clear.
#[isr_safe]
fn fire8(first: u8, s: u32) {
    var p: u8 = 0
    while p < 8 {
        if (s >> (4 * p)) & 0xF != 0 {
            event.fire(&EDGES[(first + p) & 31])
        }
        p += 1
    }
}

// A wait on a pin change: calling it is what makes a program use this
// module and so bind the handler above. It does nothing else.
pub fn wanted() {}
