// mote: check
// A once-run spawn of async fn main in a match arm or an or_else block
// still runs at most once, so its dropped Result is accepted
// (docs/async.md §6).
affine struct Led { pin: u8 }
fn led(pin: u8) -> Led { Led { pin: pin } }
fn close(l: Led) {
    let Led { pin } = l
}

async fn blink(l: Led) -> never {
    loop {}
}
async fn relay(l: Led) -> never {
    loop {}
}
async fn main() {
    match pick() {
        0 => {
            spawn blink(led(0))
            ready()
        }
        _ => {}
    }
    spawn relay(led(1)).or_else { it.l.close() }
}
fn pick() -> u8 { 0 }
fn ready() {}
