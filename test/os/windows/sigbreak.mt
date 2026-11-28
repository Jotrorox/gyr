// mote: check --host windows-x86_64
// A console control event to the process group (docs/windows.md §5.5):
// signal.send(0, SIGBREAK) is GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT,
// 0), which reaches every process attached to this console, this one too:
// Windows runs the console handler on a thread of its own, and the #[isr]
// fn's wake makes main's task look again. The same with Ctrl+C for
// SIGINT, which the runtime takes even if the program was started
// ignoring it (docs/windows.md §4.4). SIGTERM, the console's close, is no
// event a program can send: EINVAL (22). Run with a console of its own
// (test/windows/runner.ps1 starts each image so), so that nothing else is
// in the group.
use exec.event
use os.signal
use os.stdio
use std.fmt

static BREAKS: Atomic<u8> = Atomic.new(0)
static INTS: Atomic<u8> = Atomic.new(0)

#[isr(SIGBREAK)]
fn on_break() {
    BREAKS.store(BREAKS.load() + 1)
    event.wake()
}

#[isr(SIGINT)]
fn on_int() {
    INTS.store(INTS.load() + 1)
    event.wake()
}

async fn main() {
    var b: [u8; 128] = [0; 128]
    signal.send(0, SIGBREAK).unwrap()
    while BREAKS.load() == 0 {
        await event.pending()
    }
    signal.send(0, SIGINT).unwrap()
    while INTS.load() == 0 {
        await event.pending()
    }
    let e = match signal.send(0, SIGTERM) { Ok(_) => 0, Err(x) => x.code }
    let m = fmt.write(&mut b, "the group's Ctrl+Break: {} handled, its Ctrl+C: {} handled; SIGTERM to it: errno {}\n",
        BREAKS.load(), INTS.load(), e).unwrap()
    stdio.out(&b[0..m])
}
