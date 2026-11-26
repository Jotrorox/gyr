// mote: check --host macos-aarch64
// thread.blocking (docs/threads.md §5.2): a thread fn that blocks (a
// sleep of 200 ms stands in for a C call) on a thread of its own, its
// result awaited by async fn main through finish, while a task of the
// executor ticks every 10 ms; then a second, quick one. run.sh runs it on
// both AArch64 hosts.
use exec.full
use fmt.sink
use hal.timer
use os.clock
use os.stdio
use thread.blocking

static var TICKS: u32 = 0

#[thread] fn slow() -> i64 {
    clock.sleep(200.ms())
    var s: i64 = 0
    for i in 0..1000 {
        s += i as i64
    }
    s
}

#[thread] fn answer() -> i64 { 42 }

async fn ticker() {
    for _ in 0..5 {
        await timer.after(10.ms())
        TICKS += 1
    }
}

async fn main() {
    var out = stdio.stdout()
    let tick = spawn ticker()
    let b = blocking.start(slow).unwrap()
    let a = await blocking.finish(b)
    let _ = sink.print(&mut out, "slow gave {}; the executor ticked meanwhile: {}\n", a, TICKS == 5)
    let c = await blocking.finish(blocking.start(answer).unwrap())
    let _ = sink.print(&mut out, "answer gave {}\n", c)
    let _ = await tick.unwrap()
}
