// mote: check --host macos-aarch64
// Two signals, two handlers (docs/os.md §10): SIGTERM and SIGINT, each an
// #[isr] fn that sets its bit in an Atomic and wakes the executor with
// exec.event.wake(), #[isr_safe]. A child (/bin/sh) sends this process
// SIGTERM, then SIGINT; main's task waits on the executor until both bits
// are there, looking at them each time it is polled (event.pending()),
// and the executor sleeps between: no deadline is queued and nothing is
// armed, but a handled signal can still wake a task, so it does not end.
// SIGTERM, unhandled, would end the process. run.sh runs it on both AArch64 hosts.
use exec.event
use os.process
use os.signal
use os.stdio
use std.fmt

static SEEN: Atomic<u8> = Atomic.new(0)

#[isr(SIGTERM)]
fn on_term() {
    SEEN.store(SEEN.load() | 1)
    event.wake()
}

#[isr(SIGINT)]
fn on_int() {
    SEEN.store(SEEN.load() | 2)
    event.wake()
}

async fn main() {
    var b: [u8; 96] = [0; 96]
    let n = fmt.write(&mut b, "kill -TERM {}; sleep 1; kill -INT {}", signal.id(), signal.id()).unwrap()
    var cmd = process.command("/bin/sh")
    process.arg(&mut cmd, "-c")
    process.arg(&mut cmd, &b[0..n])
    let child = process.start(&cmd).unwrap()
    var polls: u32 = 0
    while SEEN.load() != 3 {
        polls += 1
        // pending until the next poll, which a handler's wake makes; with
        // no deadline queued and nothing armed, the executor sleeps
        await event.pending()
    }
    let st = process.wait(child).unwrap()
    let m = fmt.write(&mut b, "SIGTERM and SIGINT handled (the child's status {}, woken {})\n", st.code,
        if polls <= 2 { "once for each" } else { "more often" }).unwrap()
    stdio.out(&b[0..m])
}
