// mote: size --tasks
// A tick Timer0's prescaler cannot make at 16 MHz: one error at mote.toml,
// naming the four it can.
use hal.timer

async fn main() {
    await timer.after(1.ms())
}
