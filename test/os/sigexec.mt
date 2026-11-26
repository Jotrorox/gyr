// mote: check --host macos-aarch64
// A signal wakes a task while the executor sleeps (docs/os.md §10): main
// starts a child (/bin/sh) that waits a second and sends this process
// SIGINT, then waits for the handler's Signal; nothing else is armed and
// no deadline is queued, so the executor sleeps in its wake source, with
// the handled signals let through for that wait alone (epoll_pwait's mask
// on Linux, an EVFILT_SIGNAL event on macOS). The handler's signal() is
// #[isr_safe] and wakes main, which reaps the child and ends. Without a
// handler the executor would end at once: nothing could wake a task.
// run.sh runs it on both AArch64 hosts.
use exec.full.Signal
use os.process
use os.signal
use os.stdio
use std.fmt

static INT: Signal<u8> = Signal.new()

#[isr(SIGINT)]
fn on_int() {
    INT.signal(1)
}

async fn main() {
    var b: [u8; 96] = [0; 96]
    let n = fmt.write(&mut b, "sleep 1; kill -INT {}", signal.id()).unwrap()
    var cmd = process.command("/bin/sh")
    process.arg(&mut cmd, "-c")
    process.arg(&mut cmd, &b[0..n])
    let child = process.start(&cmd).unwrap()
    let v = await INT.wait()
    let st = process.wait(child).unwrap()
    let m = fmt.write(&mut b, "woken by SIGINT ({}), the child's status {}\n", v, st.code).unwrap()
    stdio.out(&b[0..m])
}
