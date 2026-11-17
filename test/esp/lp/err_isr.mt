// mote: build --target esp32c6 -o /dev/null
// The LP core's interrupts are the sources of its status register
// (LOADED_CORES, docs/rv32.md §16): UART0 is the HP core's.
core lp {
    #[isr(UART0)]
    fn rx() {}   // error@+0: #[isr(UART0)]: core lp's interrupts are the sources of its status register (LOADED_CORES), and UART0 is none of them

    async fn main() -> never {
        loop {}
    }
}

fn main() -> never {
    core.lp.start()
    loop {}
}
