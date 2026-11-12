// mote: size --tasks
// A tick the micro executor's alarm cannot keep up with: one error at
// mote.toml.
use hal.timer

async fn main() {
    await timer.after(1.ms())
}
