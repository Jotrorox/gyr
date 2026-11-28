// mote: check
// The echo server under IOCP (docs/windows.md §5.2, §8): task 75's echo
// server (test/uring/echo) on Windows, a task per connection from the
// pool of the data stack conns, every accept, read and write waiting
// through an AFD poll that completes on the executor's completion port.
//
// One image, two processes: started with no argument it is the server. It
// listens on two free ports of 127.0.0.1 and starts itself again (argument
// 0 is its path) as the client, `client N PORT CTLPORT`. The client makes
// N connections (at most 64 connects under way), each a task of the pool
// of cconns, sends a 32-byte message on every one three times and compares
// each echo, then — every connection still open, each task's read waiting
// in the port — makes one connection to the control port. The server, its
// N connections open and silent, measures itself over IDLE_MS (its CPU
// time and its working set), writes the line to the client and to stdout,
// and waits for the client, whose own line says what it saw.
// test/windows/echo.sh checks both lines.
use exec.event
use hal.timer
use os.env
use os.process
use os.socket
use os.socket.tcp
use os.stdio
use std.fmt
use std.str

// How long the server sits idle while it measures itself.
const IDLE_MS: u64 = 2000

// The connects under way at once.
const CONNECTING: u32 = 64

static var LIVE: u32 = 0
static var PEAK: u32 = 0
static var ECHOED: u64 = 0
static var REFUSED: u32 = 0

// the client's counts
static var STARTED: u32 = 0
static var PENDING: u32 = 0
static var MADE: u32 = 0
static var ROUNDS_OK: u32 = 0
static var BAD: u32 = 0
static var DONE: u32 = 0
static var PORT: u16 = 0

fn put(line: &[u8]) { stdio.out(line) }

// ---- the server -----------------------------------------------------------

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

async fn serve_main(n: u32) {
    let l = socket.listen(socket.localhost(0)).unwrap()
    var ctl = socket.listen(socket.localhost(0)).unwrap()
    let port = socket.local_addr(&l).unwrap().port
    let cport = socket.local_addr(&ctl).unwrap().port
    // the client: this image again
    var me: [u8; 512] = [0; 512]
    let ml = env.arg(0, &mut me).unwrap()
    var cmd = process.command(&me[0..ml])
    var a: [u8; 16] = [0; 16]
    process.arg(&mut cmd, "client")
    let k = fmt.write(&mut a, "{}", n).unwrap()
    process.arg(&mut cmd, &a[0..k])
    let k2 = fmt.write(&mut a, "{}", port).unwrap()
    process.arg(&mut cmd, &a[0..k2])
    let k3 = fmt.write(&mut a, "{}", cport).unwrap()
    process.arg(&mut cmd, &a[0..k3])
    let child = process.start(&cmd).unwrap()
    match spawn server(l) {
        Ok(_) => {}
        Err(b) => socket.close(b.listener),
    }
    // the client's last connection: everything it echoed is done
    var c = (await socket.accept(&mut ctl)).unwrap()
    var one: [u8; 1] = [0]
    let _ = await c.read(&mut one)
    let cpu = process.cpu_us()
    await timer.after(IDLE_MS.ms())
    let idle = process.cpu_us() - cpu
    let rss = process.resident_kb()
    var b: [u8; 200] = [0; 200]
    let m = fmt.write(&mut b, "echo: {} connections at once ({} now, {} refused), {} bytes echoed in {} us of CPU; resident {} KB; idle {} ms: {} us of CPU ({} %)\n", PEAK, LIVE, REFUSED, ECHOED, cpu, rss, IDLE_MS, idle, idle / (IDLE_MS * 10)).unwrap()
    put(&b[0..m])
    let _ = await c.write(&b[0..m])
    tcp.close(c)
    socket.close(ctl)
    let st = process.wait(child).unwrap()
    let m2 = fmt.write(&mut b, "server: the client ended with status {}\n", st.code).unwrap()
    put(&b[0..m2])
}

// ---- the client -----------------------------------------------------------

#[pool(dynamic, stack = cconns)]
async fn talk(id: u32) {
    let r = await tcp.connect(socket.localhost(PORT))
    PENDING -= 1
    var s = match r {
        Ok(s) => s,
        Err(_) => {
            BAD += 1
            DONE += 1
            return
        }
    }
    MADE += 1
    var msg: [u8; 32] = [0; 32]
    var i: usize = 0
    while i < 32 {
        msg[i] = 97 + ((id as usize + i) % 26) as u8
        i += 1
    }
    var good = true
    var round: u32 = 0
    while round < 3 && good {
        if (await s.write(&msg)).is_err() {
            good = false
            break
        }
        var back: [u8; 32] = [0; 32]
        var got: usize = 0
        while got < 32 {
            match await s.read(&mut back[got..32]) {
                Ok(0) => break,
                Ok(k) => { got += k }
                Err(_) => break,
            }
        }
        if got != 32 || !str.eq(&back, &msg) {
            good = false
        }
        round += 1
    }
    if good { ROUNDS_OK += 1 } else { BAD += 1 }
    DONE += 1
    // held open, silent, until the process ends: a read waiting in the port
    var hold: [u8; 1] = [0]
    let _ = await s.read(&mut hold)
    tcp.close(s)
}

async fn client_main(n: u32, port: u16, cport: u16) {
    PORT = port
    var id: u32 = 0
    while id < n {
        if PENDING >= CONNECTING {
            await timer.after(1.ms())
            continue
        }
        PENDING += 1
        STARTED += 1
        match spawn talk(id) {
            Ok(_) => {}
            Err(_) => {
                PENDING -= 1
                BAD += 1
                DONE += 1
            }
        }
        id += 1
    }
    while DONE < n {
        await timer.after(10.ms())
    }
    var c = (await tcp.connect(socket.localhost(cport))).unwrap()
    let _ = await c.write("!")
    var b: [u8; 200] = [0; 200]
    var got: usize = 0
    loop {
        match await c.read(&mut b[got..200]) {
            Ok(0) => break,
            Ok(k) => { got += k }
            Err(_) => break,
        }
        if got > 0 && b[got - 1] == 10 { break }
    }
    tcp.close(c)
    var o: [u8; 160] = [0; 160]
    let m = fmt.write(&mut o, "client: {} connections made, {} with three echoes right, {} failed; the server said {} bytes\n", MADE, ROUNDS_OK, BAD, got).unwrap()
    put(&o[0..m])
    process.exit(if BAD == 0 && MADE == n { 0 } else { 1 })
}

fn number(i: usize) -> u32 {
    var b: [u8; 16] = [0; 16]
    match env.arg(i, &mut b) {
        Some(k) => match str.parse_u32(&b[0..k]) { Some(v) => v, None => 0 },
        None => 0,
    }
}

async fn main() {
    var w: [u8; 8] = [0; 8]
    let role = env.arg(1, &mut w)
    let client = match role { Some(k) => str.eq(&w[0..k], "client"), None => false }
    if client {
        await client_main(number(2), number(3) as u16, number(4) as u16)
    } else {
        let n = number(1)
        await serve_main(if n == 0 { 10000 } else { n })
    }
}
