// The SIO FIFO's interrupt (docs/cores.md §5): how the other core wakes a
// task of this core's executor that awaits a Spsc (or a shared Channel or
// Watch). A Spsc on the FIFO interrupts when a word comes; a ring's other
// end rings it, a word through the FIFO, once the awaiting end has said it
// sleeps. The interrupt is a level (a word waiting, or a sticky error
// flag), so the handler turns it off at the NVIC and wakes the waiters,
// which turn it on again when they wait again. Each core takes its own:
// SIO_IRQ_PROC0 is core 0's line, and core 1's program binds this handler
// to its own (SIO_IRQ_PROC1 on the RP2040, CORE_VECTORS; the RP2350's one
// line per core), each program with its own W. This module binds the
// handler only when a program with an executor awaits one of them.

use exec.event

// The tasks of this program's full executor that wait for the other core:
// a set of ready bits (any number of tasks may wait, each on its own end;
// a wake polls them all, and each looks at its own end again). The micro
// executor polls every task when woken.
pub static W: Atomic<u32> = Atomic.new(0)

// Each core's program binds its own handler, on its own FIFO's line.
pub const PER_CORE: bool = true

#[isr(SIO_IRQ_PROC0)]
fn woken() {
    fifo_irq_off()
    SIO_FIFO_ST = 0xC    // wof and roe, cleared
    if event.exec_full() {
        event.wake_set(W.swap(0))
    } else {
        event.wake()
    }
}

// The awaiting task joins the set (full executor) and turns the interrupt
// on; one that is already true interrupts at once, so no wake is lost.
pub fn arm() {
    if event.exec_full() {
        W.or(event.me())
    }
    fifo_irq_on()
}

// An awaited end: the compiler calls this before it in a program that
// runs an executor, which is what makes the program use this module and
// so bind the handler above (docs/cores.md §5).
pub fn wanted() {}

// A wake from this core for its own waiters (a shared Channel's sender on
// the receiver's core, a Watch's reader on the writer's): the set, at once.
#[isr_safe]
pub fn local() {
    if event.executor() {
        if event.exec_full() {
            event.wake_set(W.swap(0))
        } else {
            event.wake()
        }
    }
}
