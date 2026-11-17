// The simulator's network device's interrupt on an ESP part (docs/sim_net.md
// §6, §8): irq.arm.mt's handler on the source the part's simnet.mt names,
// FROM_CPU_INTR3 on the ESP32-C3, which the startup routes through the
// interrupt matrix. Bound only when a program uses it, through recv.

use exec.event

// The full executor's waker slot of the receiver (docs/exec.md §14.5).
pub static RX: Atomic<u8> = Atomic.new(0)

#[isr(FROM_CPU_INTR3)]
fn received() {
    NET_CTRL = 0
    if event.exec_full() {
        event.fire(&RX)   // the receiver alone
    } else {
        event.wake()
    }
}

// A recv that may wait: calling it is what makes a program use this
// module and so bind the handler above. It does nothing else.
pub fn wanted() {}
