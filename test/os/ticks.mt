// mote: check --host macos-aarch64
// The timer queue on a host (docs/exec.md §16): three tasks wait 30, 10
// and 20 ms and note their names in the order they wake; main waits for
// each by its handle. The order is the deadlines', and main ends after
// the last: the process ends when async fn main returns. run.sh runs it
// on both AArch64 hosts.
use hal.timer
use os.stdio

static var ORDER: [u8; 3] = [0; 3]
static var N: usize = 0

async fn sleeper(name: u8, ms: u64) {
    await timer.after(ms.ms())
    ORDER[N] = name
    N += 1
}

async fn main() {
    let a = spawn sleeper(97, 30)
    let b = spawn sleeper(98, 10)
    let c = spawn sleeper(99, 20)
    match a { Ok(h) => await h, Err(_) => {} }
    match b { Ok(h) => await h, Err(_) => {} }
    match c { Ok(h) => await h, Err(_) => {} }
    stdio.out("order ")
    stdio.out(&ORDER)
    stdio.out("\n")
}
