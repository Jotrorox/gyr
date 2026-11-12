// mote: check
// The driver loads the program, which runs on one state machine, so a
// program has one strip (docs/drivers.md §9.1; docs/program.md §10.3): a
// second driver call is refused at it, with a note at the first.
use ws2812

fn main() -> never {
    var a = ws2812.driver(pin = GPIO16, count = 4)
    var b = ws2812.driver(pin = GPIO17, count = 4) // error@+0: 'ws2812.driver' loads program 'ws2812', which runs on one state machine, so a program calls it once
    loop {}
}
