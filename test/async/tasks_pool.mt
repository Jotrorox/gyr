// mote: size --tasks
// #[pool(N)] reserves N static slots, so a spawn inside a loop is fine;
// `await spawn` waits for a free one. Every slot counts against the
// micro executor's 8 tasks (docs/async.md §6). By hand:
//
//   job.state   tag u8 [0] + ret: u8 [1] + id: u8 [1] (a parameter,
//               read before job completes, when ret is written:
//               they share byte 1)                                   = 2
//               x 3 slots (#[pool(3)])                              = 6
//   led.state   tag u8                                               = 1
//               x 1 slot (spawned once, outside any loop)           = 1
//   main.state  tag u8 (1) + i: u8 (1, live across `await spawn`)   = 2
//               x 1 slot                                            = 2
//   RAM: 2 + 1 + 6 = 9 bytes in 1 + 1 + 3 = 5 of 8 slots.
static GO: Atomic<bool> = Atomic.new(false)
static TICK: Atomic<bool> = Atomic.new(false)

#[pool(3)]
async fn job(id: u8) -> u8 {
    await GO.wait()
    id *% 2
}

async fn led() -> never {
    loop { await TICK.wait() }
}

async fn main() {
    spawn led()
    var i: u8 = 0
    while i < 6 {
        let h = await spawn job(i)
        i += 1
    }
}
