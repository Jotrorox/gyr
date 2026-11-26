// mote: check --host macos-aarch64
// The Phase 3 web server on a host (docs/net.md §14, docs/os.md §11):
// test/http/gate/net.mt's serve lines, unchanged (run.sh compares them),
// with std.net's handles the host's Tier 3 implementation over std.os's
// sockets and std.http's keep-alive loop over them, as on the ESP32-C3.
// The page is the gate's file. main listens on a free port of the
// machine, and a client task of the same program connects to it over the
// loopback interface, asks for /temp and then / with Connection: close,
// and prints what came back; the reading is a constant here, as the
// SHT40 is the gate's. run.sh runs it on each host that runs here.
use exec.full.{with_timeout, Watch}
use net
use os.signal
use os.stdio
use std.http
use std.http.{Get, Invalid}

const PAGE: [u8] = comptime io.read_bytes("../../http/gate/index.html")

struct Sample {
    seq: u16,
    temp: q<8, 8>,
}

static latest: Watch<Sample> = Watch.new()

// ---- serve: the same lines in web/web.mt and test/http/gate/net.mt (http.sh checks)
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

// Both requests on one connection, then everything the server sent until
// it closed.
async fn client(port: u16) {
    var s = (await net.connect(net.ip(127, 0, 0, 1), port)).unwrap()
    (await s.write_all("GET /temp HTTP/1.1\r\nHost: mote.local\r\n\r\nGET / HTTP/1.1\r\nHost: mote.local\r\nConnection: close\r\n\r\n")).unwrap()
    var buf: [u8; 2048] = [0; 2048]
    var at: usize = 0
    loop {
        let n = (await s.read(&mut buf[at..2048])).unwrap()
        if n == 0 {
            break
        }
        at += n
    }
    s.close()
    stdio.out(&buf[0..at])
}

async fn main() {
    latest.set(Sample { seq: 7, temp: 21.5 })
    // a port of this process's own, so that two runs at once do not meet
    var port = 20000 + (signal.id() % 20000) as u16
    var l = net.listen(port, 64)
    while l.is_err() {
        port += 1
        l = net.listen(port, 64)
    }
    let _ = spawn server(l.unwrap())
    await client(port)
}
