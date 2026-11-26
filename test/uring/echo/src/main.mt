// mote: size --tasks --host linux-aarch64
// Task 75's echo server (docs/os.md §3.5): a TCP echo server with a task
// per connection, drawn from the data stack `conns` (mote.toml), each
// task's state a 64-byte buffer and its stream, so 10 000 connections at
// once are 10 000 instances of one pool. On linux-aarch64 every accept,
// read and write is one io_uring SQE whose completion wakes its task, the
// task parked with its waker in the user-data field (or, built with
// --wake epoll, readiness then the call); on macos-aarch64 it is kqueue.
//
// It listens on two free ports of 127.0.0.1 and prints them; the echo
// port takes the test client's connections (test/net/netclient.c, sock
// mode), and the control port its last one: then, with every connection
// still open and silent, the server measures itself over IDLE_MS — its
// CPU time (os.process.cpu_us: utime + stime of /proc/self/stat on Linux,
// getrusage on macOS) and its resident set (os.process.resident_kb:
// VmRSS of /proc/self/status, ru_maxrss on macOS) — writes the line to
// the client and to stdout, and ends. test/uring/run.sh checks the
// numbers.
use hal.timer
use os.process
use os.socket
use os.socket.tcp
use os.stdio
use std.fmt

// How long the server sits idle while it measures itself.
const IDLE_MS: u64 = 2000

static var LIVE: u32 = 0
static var PEAK: u32 = 0
static var ECHOED: u64 = 0
static var REFUSED: u32 = 0

#[pool(dynamic, stack = conns)]
async fn serve(var c: tcp.TcpStream) {
    LIVE += 1
    if LIVE > PEAK {
        PEAK = LIVE
    }
    var b: [u8; 64] = [0; 64]
    loop {
        let n = match await c.read(&mut b) {
            Ok(n) => n,
            Err(_) => 0,
        }
        if n == 0 {
            break
        }
        ECHOED += n as u64
        if (await c.write(&b[0..n])).is_err() {
            break
        }
    }
    tcp.close(c)
    LIVE -= 1
}

async fn server(listener: socket.TcpListener) -> never {
    var l = listener
    loop {
        match await socket.accept(&mut l) {
            Ok(s) => {
                match spawn serve(s) {
                    Ok(_) => {}
                    Err(b) => {
                        REFUSED += 1
                        tcp.close(b.c)
                    }
                }
            }
            Err(_) => {}
        }
    }
}

fn put(line: &[u8]) { stdio.out(line) }

async fn main() {
    let l = socket.listen(socket.localhost(0)).unwrap()
    var ctl = socket.listen(socket.localhost(0)).unwrap()
    var b: [u8; 160] = [0; 160]
    let n = fmt.write(&mut b, "listening {} {}\n", socket.local_addr(&l).unwrap().port, socket.local_addr(&ctl).unwrap().port).unwrap()
    put(&b[0..n])
    spawn server(l)
    // the client's last connection: everything it echoed is done
    var c = (await socket.accept(&mut ctl)).unwrap()
    var one: [u8; 1] = [0]
    let _ = await c.read(&mut one)
    let cpu = process.cpu_us()
    await timer.after(IDLE_MS.ms())
    let idle = process.cpu_us() - cpu
    let rss = process.resident_kb()
    let m = fmt.write(&mut b, "echo: {} connections at once ({} now, {} refused), {} bytes echoed in {} us of CPU; resident {} KB; idle {} ms: {} us of CPU ({} %)\n", PEAK, LIVE, REFUSED, ECHOED, cpu, rss, IDLE_MS, idle, idle / (IDLE_MS * 10)).unwrap()
    put(&b[0..m])
    let _ = await c.write(&b[0..m])
    tcp.close(c)
    socket.close(ctl)
}
