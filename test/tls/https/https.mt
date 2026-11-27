// mote: check --host macos-aarch64
// The Phase 3 web server with tls (docs/tls.md §10): test/os/http's
// server, its connections wrapped by tls.accept under the credentials of
// test/tls/certs/p256.cred (loaded with from_bytes), std.http's keep-alive
// loop over the Conn unchanged, close_notify at the end. main listens on a
// free port of the machine, prints it, serves CONNS connections one after
// another and returns; test/tls/run.sh points curl at it.
use exec.full.with_timeout
use hal.host
use net
use os.env
use os.signal
use os.stdio
use std.bytes
use std.fmt
use std.http
use std.http.{Get, Invalid}
use tls

const PAGE: [u8] = comptime io.read_bytes("../../http/gate/index.html")
const CRED: [u8] = comptime io.read_bytes("../certs/p256.cred")

struct Sample {
    seq: u16,
    temp: q<8, 8>,
}

static var LATEST: Sample = Sample { seq: 7, temp: 21.5 }

// ---- serve: test/os/http's lines, the stream a TLS connection
async fn serve(conn: net.TcpStream, cred: &tls.Credentials) -> Result<(), tls.Error> {
    var s = (await tls.accept(conn, cred))?
    var buf: [u8; ..384] = []
    while let Ok(req) = await with_timeout(10.s(), http.read_request(&mut s, &mut buf)) {
        match (req.method, req.path) {
            (Get, "/") => await http.respond(&mut s, 200, "text/html", &PAGE),
            (Get, "/temp") => await http.respond_fmt(&mut s, 200, "application/json",
                "{{\"seq\": {}, \"c\": {}}}", LATEST.seq, LATEST.temp),
            (Invalid, _) => await http.refuse(&mut s, req.error),
            _ => await http.respond(&mut s, 404, "text/plain", "not found"),
        }
        if !req.keep_alive {
            break
        }
    }
    await s.shutdown()
    s.close()
    Ok(())
}
// ---- end serve

fn say(what: &[u8], n: u32) {
    var b: [u8; 64] = [0; 64]
    let m = fmt.write(&mut b, "{} {}\n", what, n).unwrap()
    stdio.out(&b[0..m])
}

async fn main() {
    let cred = bytes.from_bytes<tls.Credentials>(&CRED).unwrap()
    // the connections to serve: the first argument, else 2
    var conns: u32 = 2
    var a: [u8; 16] = [0; 16]
    match env.arg(1, &mut a) {
        Some(n) => {
            conns = 0
            for i in 0..n {
                conns = conns * 10 + (a[i] - 0x30) as u32
            }
        }
        None => {}
    }
    // a port of this process's own, so that two runs at once do not meet
    var port = 20000 + (signal.id() % 20000) as u16
    var l = net.listen(port, 8)
    while l.is_err() {
        port += 1
        l = net.listen(port, 8)
    }
    var listener = l.unwrap()
    say("port", port as u32)
    var failed: u32 = 0
    for _ in 0..conns {
        let c = await listener.accept()
        match await serve(c, &cred) {
            Ok(_) => {}
            Err(_) => { failed += 1 }
        }
    }
    say("served", conns)
    say("failed", failed)
    host.exit(failed as i32)
}
