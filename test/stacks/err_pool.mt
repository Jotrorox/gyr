// mote: check
// A task with several instances cannot hold a growing array across an
// await (docs/stacks.md §3.4): its instances' arrays would share one
// stack, each pushing while another's may be on top.
use hal.timer

#[pool(2)]
async fn worker(n: u8) {
    // error@+1: 'acc' is held across an await in 'worker', and task 'worker' runs several instances (#[pool]); their arrays would share one stack (docs/stacks.md §3.4)
    var acc: [u8; >..] = []
    loop {
        acc.push(n)
        await timer.after(1.ms())
    }
}

async fn main() {
    let _ = spawn worker(1)
    let _ = spawn worker(2)
    loop { await timer.after(1.ms()) }
}
