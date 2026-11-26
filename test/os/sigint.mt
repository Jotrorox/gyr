// mote: check --host macos-aarch64
// A SIGINT the program sends itself, handled by its #[isr(SIGINT)] fn
// (docs/os.md §10, docs/host.md §16): _start installed on_int as the
// signal's handler (rt_sigaction on Linux, sigaction on macOS), so the
// signal does not end the process; the handler, held to the ISR rules,
// counts into an Atomic, and a Critical it shares with main is updated in
// main's masked section (Critical's set blocks the handled signals on a
// host). A signal a process sends itself is delivered before kill
// returns: after each raise the count is up. run.sh runs it on both
// AArch64 hosts.
use os.signal
use os.stdio
use std.fmt

static COUNT: Atomic<u8> = Atomic.new(0)
static LAST: Critical<u16> = Critical.new(0)

#[isr(SIGINT)]
fn on_int() {
    COUNT.store(COUNT.load() + 1)
    LAST.set(LAST.get() + 100)
}

fn main() -> u8 {
    var b: [u8; 64] = [0; 64]
    var i: u8 = 0
    while i < 3 {
        signal.raise(SIGINT).unwrap()
        let n = fmt.write(&mut b, "after raise {}: {} handled\n", i + 1, COUNT.load()).unwrap()
        stdio.out(&b[0..n])
        i += 1
    }
    LAST.set(LAST.get() + 1)
    let n = fmt.write(&mut b, "the shared value: {}\n", LAST.get()).unwrap()
    stdio.out(&b[0..n])
    if COUNT.load() == 3 { 0 } else { 1 }
}
