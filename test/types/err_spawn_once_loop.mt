// mote: check
// A spawn of async fn main inside a loop may run more than once, so it is
// not always Ok (docs/async.md §6): its Result, whose Busy holds the
// affine argument, must be handled.
affine struct Led { pin: u8 }
fn led(pin: u8) -> Led { Led { pin: pin } }

async fn blink(l: Led) {
    l.leak()
}
async fn main() {
    var i: u8 = 0
    while i < 2 {
        // error@+1: the result of this spawn is dropped, but its error Busy<blink> holds the affine arguments when no slot is free; handle it with .or_else { ... } or match, or write 'await spawn' to wait for a slot
        spawn blink(led(i))
        i += 1
    }
}
