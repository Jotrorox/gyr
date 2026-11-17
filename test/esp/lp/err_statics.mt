// mote: build --target esp32c6 -o /dev/null
// The LP core's statics go between its image and its stack top in its 16 KB
// (docs/cores.md §11, docs/rv32.md §16): 15400 bytes of them do not fit.
use hal.timer

static var BUF: [u8; 15400] = [0; 15400]

core lp {
    async fn main() -> never {
        var i: usize = 0
        loop {
            BUF[i] = BUF[i] +% 1
            i = (i + 1) % 15400
            await timer.after(1.ms())
        }
    }
}

fn main() -> never {
    core.lp.start()
    loop {}
}
