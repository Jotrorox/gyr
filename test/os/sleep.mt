// mote: check --host macos-aarch64
// Waits where no executor runs (docs/exec.md §16, docs/os.md §6): a plain
// fn main's `timer.after(d).block()` sleeps the thread for d on the spot
// (there is no tick to count on a host), as os.clock.sleep does; both
// take at least their time and almost no CPU. run.sh runs it on both
// AArch64 hosts. Almost none is under 25 ms: Windows counts CPU time in
// whole clock ticks of 15.625 ms (GetProcessTimes), one of which can come
// while the program runs; a spin through the 50 ms would count three.
use hal.timer
use os.clock
use os.stdio

fn main() -> u8 {
    let t = clock.now()
    let c = clock.cpu_time()
    timer.after(30.ms()).block()
    let a = clock.elapsed(&t)
    clock.sleep(20.ms())
    let b = clock.elapsed(&t)
    if a < 30.ms() || b < 50.ms() || clock.cpu_time() - c >= 25.ms() {
        stdio.out("sleep: FAIL\n")
        return 1
    }
    stdio.out("sleep: 30 ms in timer.after(..).block() and 20 ms in clock.sleep, asleep\n")
    0
}
