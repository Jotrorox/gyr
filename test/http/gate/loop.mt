// mote: size --tasks --std ../../../std
// The web-server gate without a radio (docs/wifi.md §9): web.mt's server
// (the lines between the serve markers are the same, which
// test/hw/esp32c3/http.sh checks) and 64 client connections to port 80
// of the one stack, over std.net's loopback device, eight tasks of eight
// as the board's test client multiplexes them. Each connection fetches
// /temp and / in turn, ROUNDS times each, PACE apart, on one connection
// (keep-alive), every response checked (the status, the page byte for
// byte, the JSON's shape and the sensor's reading); then it sends
// nothing, and the time from its last response to the server's close is
// measured: ten seconds. The records go to the USB-Serial-JTAG log in
// the format of the board's http.log, which test/hw/check_http.sh reads.
use exec.event
use exec.full.{Channel, with_timeout, Watch}
use fmt
use hal.{i2c, timer, usbjtag}
use net
use sht40
use std.http
use std.http.{Get, Invalid}
use std.test.loopback

const PAGE: [u8] = comptime io.read_bytes("index.html")

struct Sample {
    seq: u16,
    temp: q<8, 8>,
}

static latest: Watch<Sample> = Watch.new()

// ---- serve: the same lines in web/web.mt and test/http/gate/loop.mt (http.sh checks)
#[pool(dynamic, stack = conns)]
async fn serve(var conn: net.TcpStream) {
    var buf: [u8; ..384] = []
    while let Ok(req) = await with_timeout(10.s(), http.read_request(&mut conn, &mut buf)) {
        match (req.method, req.path) {
            (Get, "/") => await http.respond(&mut conn, 200, "text/html", &PAGE),
            (Get, "/temp") => await http.respond_fmt(&mut conn, 200, "application/json",
                "{{\"seq\": {}, \"c\": {}}}", latest.get().seq, latest.get().temp),
            (Invalid, _) => await http.refuse(&mut conn, req.error),
            _ => await http.respond(&mut conn, 404, "text/plain", "not found"),
        }
        if !req.keep_alive {
            break
        }
    }
    conn.close()
}

async fn server(listener: net.TcpListener) -> never {
    var l = listener
    loop {
        let s = await l.accept()
        match spawn serve(s) {
            Ok(_) => {}
            Err(b) => b.conn.abort(),
        }
    }
}
// ---- end serve

async fn sensor() -> never {
    var bus = i2c.i2c(GPIO5, GPIO6)
    var s = sht40.new(&mut bus)
    var seq: u16 = 0
    loop {
        if let Ok(t) = await s.read_celsius() {
            seq +%= 1
            latest.set(Sample { seq: seq, temp: t })
        }
        await timer.after(1.s())
    }
}

// ---- the clients -----------------------------------------------------------------

const CLIENTS: u8 = 64
const ROUNDS: u16 = 2
const PACE_MS: u32 = 500

// What a client saw: a connection opened, a response (path 0 "/", 1
// "/temp"; why it is wrong, 0 when it is right), the server's close
// after ms of silence.
const OPENED: u8 = 0
const GOT: u8 = 1
const CLOSED: u8 = 2
const NOCONN: u8 = 3

// why a response is wrong
const OK: u8 = 0
const STATUS: u8 = 1
const BODY: u8 = 2
const JSON: u8 = 3
const KEEP: u8 = 4

struct Rec {
    kind: u8,
    conn: u8,
    req: u16,
    path: u8,
    why: u8,
    status: u16,
    bytes: u16,
    seq: u16,
    c100: i32,
    ms: u32,
}

static RECS: Channel<Rec, 32> = Channel.new()
static DONE: Atomic<u8> = Atomic.new(0)

async fn put(r: Rec) {
    while !RECS.try_send(r) {
        await timer.after(1.ms())
    }
}

fn rec(kind: u8, conn: u8) -> Rec {
    Rec { kind: kind, conn: conn, req: 0, path: 0, why: OK, status: 0, bytes: 0, seq: 0, c100: 0, ms: 0 }
}

fn same(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false
    }
    var i: usize = 0
    while i < a.len() {
        if a[i] != b[i] {
            return false
        }
        i += 1
    }
    true
}

// Digits at b[at..]: their value and where they end (end == at: none).
struct Num {
    v: u32,
    end: usize,
}

fn digits(b: &[u8], at: usize) -> Num {
    var v: u32 = 0
    var i = at
    while i < b.len() && b[i] >= 48 && b[i] <= 57 && i < at + 9 {
        v = v * 10 + (b[i] - 48) as u32
        i += 1
    }
    Num { v: v, end: i }
}

fn starts(b: &[u8], at: usize, s: &[u8]) -> bool {
    if at + s.len() > b.len() {
        return false
    }
    same(&b[at..at + s.len()], s)
}

// {"seq": N, "c": X} with X a decimal (a sign, digits, a point and up to
// two more digits): N and X in hundredths into r; false otherwise.
fn json(b: &[u8], r: &mut Rec) -> bool {
    if !starts(b, 0, "{\"seq\": ") {
        return false
    }
    let n = digits(b, 8)
    if n.end == 8 || !starts(b, n.end, ", \"c\": ") {
        return false
    }
    r.seq = n.v as u16
    var at = n.end + 7
    var neg = false
    if at < b.len() && b[at] == 45 {
        neg = true
        at += 1
    }
    let w = digits(b, at)
    if w.end == at {
        return false
    }
    var c = (w.v * 100) as i32
    at = w.end
    if at < b.len() && b[at] == 46 {
        let f = digits(b, at + 1)
        let k = f.end - (at + 1)
        if k == 0 {
            return false
        }
        // the first two places, in hundredths
        var x = f.v
        var places = k
        while places > 2 {
            x = x / 10
            places -= 1
        }
        c += if places == 1 { (x * 10) as i32 } else { x as i32 }
        at = f.end
    }
    if at + 1 != b.len() || b[at] != 125 {
        return false
    }
    r.c100 = if neg { 0 - c } else { c }
    true
}

// One request on conn k of a group and its response, checked into a
// record; false when it was wrong (the group stops using the connection).
async fn fetch(conn: &mut net.TcpStream, id: u8, req: u16, buf: &mut [u8; ..1024]) -> bool {
    let temp = req & 1 == 0
    await http.request(conn, Get, "mote.local", if temp { "/temp" } else { "/" }, "", "")
    let r = await http.read_response(conn, buf)
    var g = rec(GOT, id)
    g.req = req
    g.path = if temp { 1 } else { 0 }
    g.status = r.status
    g.bytes = r.body.len() as u16
    if r.status != 200 {
        g.why = STATUS
    } else if !r.keep_alive {
        g.why = KEEP
    } else if temp {
        if !json(r.body, &mut g) || g.c100 < -4000 || g.c100 > 12500 {
            g.why = JSON
        }
    } else if !same(r.body, &PAGE) {
        g.why = BODY
    }
    let ok = g.why == OK
    await put(g)
    ok
}

// A group of four connections, as the board's test client multiplexes its
// 64: each opened, then ROUNDS rounds of /temp and / on each, PACE apart;
// then the silence, each connection timed from its last response to the
// server's close. A connection that cannot be opened traps: the run fails.
const GROUPS: u8 = 16

async fn round(conn: &mut net.TcpStream, ok: bool, id: u8, req: u16, buf: &mut [u8; ..1024]) -> bool {
    if !ok {
        return false
    }
    await fetch(conn, id, req, buf)
}

async fn silence(var conn: net.TcpStream, id: u8, since: u32) {
    var one: [u8; 1] = [0]
    let _ = await conn.read(&mut one)
    var r = rec(CLOSED, id)
    r.ms = (event.now() -% since) / 1000
    await put(r)
    conn.close()
}

#[pool(16)]
async fn client(group: u8) {
    var buf: [u8; ..1024] = []
    let id = group * 4
    var a = (await net.connect(net.addr(), 80)).unwrap()
    await put(rec(OPENED, id))
    var b = (await net.connect(net.addr(), 80)).unwrap()
    await put(rec(OPENED, id + 1))
    var c = (await net.connect(net.addr(), 80)).unwrap()
    await put(rec(OPENED, id + 2))
    var d = (await net.connect(net.addr(), 80)).unwrap()
    await put(rec(OPENED, id + 3))
    var oa = true
    var ob = true
    var oc = true
    var od = true
    var last: u32 = 0
    var req: u16 = 1
    while req <= ROUNDS * 2 {
        oa = await round(&mut a, oa, id, req, &mut buf)
        ob = await round(&mut b, ob, id + 1, req, &mut buf)
        oc = await round(&mut c, oc, id + 2, req, &mut buf)
        od = await round(&mut d, od, id + 3, req, &mut buf)
        last = event.now()
        req += 1
        if req <= ROUNDS * 2 {
            await timer.after(PACE_MS.ms())
        }
    }
    await silence(a, id, last)
    await silence(b, id + 1, last)
    await silence(c, id + 2, last)
    await silence(d, id + 3, last)
    DONE.add(4)
}

// The records, as the board's test client writes http.log's lines.
async fn logger() -> never {
    var log = fmt.logger(usbjtag.tx())
    loop {
        let r = await RECS.recv()
        if r.kind == OPENED {
            log.info("conn {} opened", r.conn)
        } else if r.kind == CLOSED {
            log.info("conn {} closed by the server after {} ms idle", r.conn, r.ms)
        } else if r.kind == NOCONN {
            log.info("conn {} FAIL no connection", r.conn)
        } else if r.why != OK {
            log.info("conn {} req {} FAIL path {} status {} bytes {} why {}", r.conn, r.req, r.path, r.status, r.bytes, r.why)
        } else if r.path == 0 {
            log.info("conn {} req {} GET / 200 {} ok", r.conn, r.req, r.bytes)
        } else {
            log.info("conn {} req {} GET /temp 200 {} ok seq {} c100 {}", r.conn, r.req, r.bytes, r.seq, r.c100)
        }
    }
}

async fn main() {
    net.init([0x02, 0, 0, 0, 0, 0x02])
    net.set_addr(net.ip(10, 0, 0, 2), net.ip(255, 255, 255, 0), 0)
    let _ = spawn net.run(loopback.loopback<16384>())
    let _ = spawn server(net.listen(80, CLIENTS).unwrap())
    let _ = spawn sensor()
    let _ = spawn logger()
    await timer.after(1.s())   // a first reading
    var i: u8 = 0
    while i < GROUPS {
        let _ = spawn client(i)
        i += 1
    }
    while DONE.load() != CLIENTS {
        await timer.after(100.ms())
    }
    await timer.after(100.ms())
}
