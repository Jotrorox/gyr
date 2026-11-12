// mote: check
// Two in streams (docs/program.md §17.10): the cpu engine keeps one FIFO
// each way, as a PIO state machine has one TX and one RX FIFO, so that a
// body that runs on one engine runs on the other; PIO refuses it too
// (test/program/pio/err_groups.mt).
program two {
    out p: 1 pin
    in a: u8
    in b: u8 // error@+0: program 'two' has two in streams, 'a' and 'b': the cpu engine keeps one FIFO from the CPU, as a PIO state machine has one, so that a body runs on either engine
    loop {
        p = a.next()
        wait 20
        p = b.next()
        wait 20
    }
}

fn main() -> never {
    let t = two.load(p = PB0).start()
    loop {}
}
