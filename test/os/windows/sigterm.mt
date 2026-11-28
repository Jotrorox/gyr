// mote: check --host windows-x86_64
// sigterm.mt on Windows (docs/windows.md §4.4, §5.5): two signals, two
// handlers, as on the POSIX hosts. main starts itself again as the child
// ("child PID"), which sends this process SIGTERM, then a second later
// SIGINT (signal.send: each signal's event, which the runtime made because
// main handles it; SIGTERM is no console event a program can send, so the
// event is the only way it comes from another process). Each handler sets
// its bit and wakes the executor with exec.event.wake(); main's task waits
// on the executor until both bits are there, and the executor sleeps
// between in the completion port.
use exec.event
use os.clock
use os.env
use os.process
use os.signal
use os.stdio
use std.fmt
use std.str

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

fn child(parent: i32) -> u8 {
    if signal.send(parent, SIGTERM).is_err() {
        return 1
    }
    clock.sleep(1.s())
    if signal.send(parent, SIGINT).is_err() {
        return 2
    }
    0
}

async fn main() {
    var w: [u8; 16] = [0; 16]
    var b: [u8; 96] = [0; 96]
    if env.count() > 2 {
        let k = env.arg(2, &mut w).unwrap()
        let pid = match str.parse_u32(&w[0..k]) { Some(v) => v as i32, None => 0 }
        process.exit(child(pid) as i32)
    }
    var me: [u8; 512] = [0; 512]
    let ml = env.arg(0, &mut me).unwrap()
    var cmd = process.command(&me[0..ml])
    process.arg(&mut cmd, "child")
    let n = fmt.write(&mut b, "{}", signal.id()).unwrap()
    process.arg(&mut cmd, &b[0..n])
    let c = process.start(&cmd).unwrap()
    var polls: u32 = 0
    while SEEN.load() != 3 {
        polls += 1
        // pending until the next poll, which a handler's wake makes; with
        // no deadline queued and nothing armed, the executor sleeps
        await event.pending()
    }
    let st = process.wait(c).unwrap()
    let m = fmt.write(&mut b, "SIGTERM and SIGINT handled (the child's status {}, woken {})\n", st.code,
        if polls <= 2 { "once for each" } else { "more often" }).unwrap()
    stdio.out(&b[0..m])
}
