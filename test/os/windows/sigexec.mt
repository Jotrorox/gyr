// mote: check --host windows-x86_64
// sigexec.mt on Windows (docs/windows.md §4.4, §5.5): main starts itself
// again as the child ("child PID"), which waits a second and sends this
// process SIGINT (signal.send: the event the runtime made for the signal
// main handles, set; its wait runs the handler on a thread of the pool);
// main waits for the handler's Signal with nothing else armed and no
// deadline queued, so the executor sleeps in the completion port, and the
// handler's post to the port wakes it. Then it reaps the child and ends.
use exec.full.Signal
use os.clock
use os.env
use os.process
use os.signal
use os.stdio
use std.fmt
use std.str

static INT: Signal<u8> = Signal.new()

#[isr(SIGINT)]
fn on_int() {
    INT.signal(1)
}

fn child(parent: i32) -> u8 {
    clock.sleep(1.s())
    match signal.send(parent, SIGINT) {
        Ok(_) => 0,
        Err(e) => e.code as u8,
    }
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
    let v = await INT.wait()
    let st = process.wait(c).unwrap()
    let m = fmt.write(&mut b, "woken by SIGINT ({}), the child's status {}\n", v, st.code).unwrap()
    stdio.out(&b[0..m])
}
