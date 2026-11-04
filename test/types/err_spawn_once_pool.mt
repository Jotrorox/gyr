// mote: check
// A once-run spawn of async fn main is always Ok only when its function
// gives the site a slot of its own (docs/async.md §6). With #[pool(N)] the
// sites share N slots, which may all be busy, so the Busy that holds the
// affine argument must still be handled.
affine struct Led { pin: u8 }
fn led(pin: u8) -> Led { Led { pin: pin } }

#[pool(1)]
async fn blink(l: Led) -> never {
    loop {}
}
async fn main() {
    // error@+1: the result of this spawn is dropped, but its error Busy<blink> holds the affine arguments when no slot is free; handle it with .or_else { ... } or match, or write 'await spawn' to wait for a slot
    spawn blink(led(0))
}
