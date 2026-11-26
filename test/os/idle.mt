// mote: check --host macos-aarch64
// An idle program is asleep, not spinning (docs/exec.md §16): a task
// waits one second in hal.timer.after, and the process's CPU time over
// that second (getrusage, os.clock.cpu_time) must stay under 20 ms; the
// executor blocks in its wake source (kqueue on macOS, io_uring on Linux)
// with the deadline as the timeout. With the argument -v it prints the
// measurement too, which run.sh logs; a failure prints it and exits 1.
use hal.host
use hal.timer
use os.clock
use os.env
use os.stdio
use std.fmt

static var STATUS: u8 = 0

fn report(wall_us: u64, cpu_us: u64) {
    var b: [u8; 96] = [0; 96]
    let n = fmt.write(&mut b, "slept {} us of wall time in {} us of CPU time\n", wall_us, cpu_us).unwrap()
    stdio.out(&b[0..n])
}

async fn main() {
    let t = clock.now()
    let c = clock.cpu_time()
    await timer.after(1.s())
    let wall = clock.elapsed(&t)
    let cpu = clock.cpu_time() - c
    var a: [u8; 4] = [0; 4]
    let verbose = match env.arg(1, &mut a) {
        Some(n) => n == 2 && a[0] == 45 && a[1] == 118,
        None => false,
    }
    if wall < 1.s() || cpu >= 20.ms() {
        stdio.out("idle: FAIL\n")
        report(wall / 1.us(), cpu / 1.us())
        host.exit(1)
    }
    stdio.out("idle: one second asleep in the wake source, under 20 ms of CPU time\n")
    if verbose {
        report(wall / 1.us(), cpu / 1.us())
    }
}
