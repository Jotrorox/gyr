// mote: check
// doc.pdf, "Concurrency": "A spawn site that runs once gets a static slot
// and needs no annotation", and its `spawn blink(gpio.pin(GP25).output())`
// is a statement of async fn main. A spawn site of async fn main outside
// any loop runs at most once, and a function without #[pool(N)] gives each
// site a slot of its own, so the spawn is always Ok (docs/async.md §6):
// its Result may be dropped although its Busy would hold an affine
// argument. That holds in a branch too, which runs at most once.
affine struct Led { pin: u8 }
fn led(pin: u8) -> Led { Led { pin: pin } }

async fn blink(l: Led) -> never {
    loop {}
}
async fn main() {
    spawn blink(led(0))
    spawn blink(led(1))
    if led_count() > 2 {
        spawn blink(led(2))
    }
}
fn led_count() -> u8 { 3 }
