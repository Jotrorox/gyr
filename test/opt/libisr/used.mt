// mote: ir --target attiny85 -v
// The program calls ticker.count(), a function of the module that holds
// the TIMER0_OVF handler: the handler is bound (docs/passes.md §2).
use ticker

fn main() -> never {
    loop {
        if ticker.count() > 10 { PORTB.pb0 = 1 }
    }
}
