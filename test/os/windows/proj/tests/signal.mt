// mote: check
// os.signal (docs/os.md §10): an #[isr(SIGINT)] fn in a test image is
// installed by its _start as in any program's, and a SIGINT the test
// raises is handled before raise returns; signal.send to another process
// ends a child; a signal to a process that is not there is ESRCH. Run by
// ../../run.sh through `mote test`, on each host.
use os.process
use os.signal
use os.sys

static HITS: Atomic<u8> = Atomic.new(0)

#[isr(SIGINT)]
fn on_int() {
    HITS.store(HITS.load() + 1)
}

#[test]
fn a_raised_sigint_is_handled() {
    signal.raise(SIGINT).unwrap()
    assert(HITS.load() == 1)
    signal.raise(SIGINT).unwrap()
    assert(HITS.load() == 2)
}

#[test]
fn a_signal_ends_a_child() {
    var cmd = process.command("cmd.exe")
    process.arg(&mut cmd, "/c")
    process.arg(&mut cmd, "ping -n 30 127.0.0.1 >nul")
    let c = process.start(&cmd).unwrap()
    signal.send(process.id(&c), SIGTERM).unwrap()
    let st = process.wait(c).unwrap()
    assert(st.code == -1 && st.signal == SIGTERM as i32)
}

#[test]
fn no_such_process_is_esrch() {
    match signal.send(0x3FFF_FFFF, SIGTERM) {
        Ok(_) => assert(false),
        Err(e) => assert(e.code == sys.ESRCH),
    }
}
