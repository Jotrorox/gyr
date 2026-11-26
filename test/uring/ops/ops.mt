// mote: check --host linux-aarch64
// The wake source's operations besides the echo (docs/os.md §3.4, §3.5),
// run by test/uring/run.sh on each source (io_uring and epoll in the
// container, kqueue on the Mac), each the same lines:
//
// - a file written and read back by awaits (os.file's write_async and
//   read_async: one IORING_OP_WRITE / READ each on io_uring);
// - deadlines of three tasks at once through the timer queue (on io_uring
//   each sleep's IORING_OP_TIMEOUT), woken in their order;
// - a read cancelled by with_timeout while it is in flight (on io_uring
//   its RECV cancelled and waited for by the Op's closer), and the
//   connection read again afterwards: the cancelled read took none of
//   the bytes that came later;
// - 100 operations submitted by 50 connections at once (a pool's
//   instances) and every one completed.
use exec.full.{Signal, Timeout, with_timeout}
use hal.timer
use os.clock
use os.file
use os.signal
use os.socket
use os.socket.tcp
use os.stdio
use os.sys
use std.fmt

static PORT: Signal<u16> = Signal.new()
static var ORDER: [u8; 3] = [0; 3]
static var WOKEN: usize = 0
static var DONE: u32 = 0

fn line(s: &[u8]) { stdio.out(s) }

async fn files() {
    // in /tmp, the process's own (the container's files are read-only)
    var pb: [u8; 48] = [0; 48]
    let pn = fmt.write(&mut pb, "/tmp/uring-ops-{}.tmp", signal.id()).unwrap()
    let path = &pb[0..pn]
    var f = file.open_with(path, sys.O_RDWR | sys.O_CREAT, file.MODE).unwrap()
    (await file.write_async(&f, "first ", 0)).unwrap()
    (await file.write_async(&f, "and then", 6)).unwrap()
    (await file.write_async(&f, " the end", 14)).unwrap()
    var b: [u8; 32] = [0; 32]
    let n = (await file.read_async(&f, &mut b, 0)).unwrap()
    var w: [u8; 80] = [0; 80]
    let m = fmt.write(&mut w, "files: {} bytes back: {}\n", n, &b[0..n]).unwrap()
    line(&w[0..m])
    let _ = file.close(f)
    let _ = file.remove(path)
}

#[pool(3)]
async fn sleeper(k: u8, ms: u64) {
    await timer.after(ms.ms())
    ORDER[WOKEN] = k
    WOKEN += 1
}

async fn deadlines() {
    let t = clock.now()
    let a = (spawn sleeper(3, 90)).unwrap()
    let b = (spawn sleeper(1, 30)).unwrap()
    let c = (spawn sleeper(2, 60)).unwrap()
    await a
    await b
    await c
    let took = clock.elapsed(&t) / 1.ms()
    var w: [u8; 80] = [0; 80]
    let m = fmt.write(&mut w, "deadlines: woken {} {} {}, the last after {}\n", ORDER[0], ORDER[1], ORDER[2], if took >= 90 { "90 ms or more" } else { "less than 90 ms" }).unwrap()
    line(&w[0..m])
}

#[pool(dynamic, stack = conns)]
async fn echo(var c: tcp.TcpStream) {
    var b: [u8; 16] = [0; 16]
    loop {
        let n = match await c.read(&mut b) {
            Ok(n) => n,
            Err(_) => 0,
        }
        if n == 0 {
            break
        }
        if (await c.write(&b[0..n])).is_err() {
            break
        }
    }
    tcp.close(c)
}

async fn server() {
    var l = socket.listen(socket.localhost(0)).unwrap()
    PORT.signal(socket.local_addr(&l).unwrap().port)
    loop {
        match await socket.accept(&mut l) {
            Ok(s) => {
                match spawn echo(s) {
                    Ok(_) => {}
                    Err(b) => {
                        line("ops: a connection was refused\n")
                        tcp.close(b.c)
                    }
                }
            }
            Err(_) => break,
        }
    }
    socket.close(l)
}

#[pool(dynamic, stack = clients)]
async fn client(port: u16) {
    var s = (await tcp.connect(socket.localhost(port))).unwrap()
    var b: [u8; 16] = [0; 16]
    var ok = true
    var r: u32 = 0
    while r < 2 {
        (await s.write("0123456789")).unwrap()
        var at: usize = 0
        while at < 10 {
            let n = (await s.read(&mut b[at..16])).unwrap()
            if n == 0 {
                break
            }
            at += n
        }
        ok = ok && at == 10 && b[9] == 57
        r += 1
    }
    tcp.close(s)
    if ok {
        DONE += 2
    }
}

async fn main() {
    await files()
    await deadlines()
    spawn server()
    let port = await PORT.wait()
    // a read that nothing answers, cancelled in flight
    var s = (await tcp.connect(socket.localhost(port))).unwrap()
    var b: [u8; 16] = [0; 16]
    let r = await with_timeout(50.ms(), s.read(&mut b))
    let first = match r {
        Err(Timeout.Elapsed) => "cancelled after 50 ms",
        Ok(_) => "answered",
    }
    (await s.write("late")).unwrap()
    let n = (await s.read(&mut b)).unwrap()
    tcp.close(s)
    var w: [u8; 96] = [0; 96]
    let m = fmt.write(&mut w, "cancel: the read {}; then {} bytes: {}\n", first, n, &b[0..n]).unwrap()
    line(&w[0..m])
    // 50 clients at once, two round trips each
    var i: u32 = 0
    while i < 50 {
        match spawn client(port) {
            Ok(_) => {}
            Err(_) => line("ops: a client was refused\n"),
        }
        i += 1
    }
    var waited: u32 = 0
    while DONE < 100 && waited < 500 {
        await timer.after(10.ms())
        waited += 1
    }
    let k = fmt.write(&mut w, "ops: {} of 100 round trips over 50 connections at once\n", DONE).unwrap()
    line(&w[0..k])
}
