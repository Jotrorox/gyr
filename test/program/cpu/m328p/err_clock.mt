// mote: check
// set_clock on a program the cpu engine runs as a burst (docs/program.md
// §17.11.7): its pin events are cycle-counted code timed for the core's
// clock when the body is lowered, which nothing rescales at run time; a
// program in isr mode rescales its step table instead.
program ws2812 {
    clock 8.mhz()
    out data: 1 pin
    in tx: u32 shift left 24
    loop {
        let b = tx.next()
        data = 1
        wait 2
        data = b
        wait 3
        data = 0
        wait 1
    }
}

fn main() -> never {
    let strip = ws2812.load(data = PB0).start()
    strip.set_clock(4.mhz()) // error@+0: program 'ws2812' runs as a burst on the cpu engine: its timing is cycle-counted code fixed when the body is lowered, which set_clock cannot rescale (isr mode rescales its step table, docs/program.md §17.11.7)
    loop {}
}
