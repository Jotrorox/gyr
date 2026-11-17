// mote: build --target esp32c6 -o /dev/null
// The LP core's 16 KB hold its image, its statics and its worst-case stack
// together (docs/cores.md §11): 15300 bytes of statics leave its 80 bytes
// of stack (its task and the LP timer's handler) too little room.
use hal.timer

static var BUF: [u8; 15300] = [0; 15300]

core lp {
    async fn main() -> never {
        var i: usize = 0
        loop {
            BUF[i] = BUF[i] +% 1
            i = (i + 1) % 15300
            await timer.after(1.ms())
        }
    }
}

fn main() -> never {
    core.lp.start()
    loop {}
}
