// mote: size --tasks
// doc.pdf's web server loop (docs/http.md §5): `while let Ok(req) = await
// with_timeout(10.s(), http.read_request(…))` is the keep-alive loop, and
// the timeout is its hook: a client that keeps the connection and sends
// nothing is given up after ten seconds, by cancelling the read where it
// waits. Three connections, each a std.test.pipe:
//   1  two requests in one segment, then silence: both answered, and the
//      loop ends by the timeout, ten seconds after the second;
//   2  a request with Connection: close: answered, and the loop ends at
//      once by keep_alive;
//   3  a request, then the peer closes: answered, and the next read gives
//      Invalid with Error.Closed, which ends the loop without an answer.
// Each logs how it ended: requests, bytes written, 1 when by the timeout.
use exec.full.with_timeout
use fmt
use hal.uart
use std.http
use std.http.{Get, Invalid}
use std.test.pipe

const PAGE: [u8; 32] = "<!doctype html><p>hello mote</p>"

struct Ended {
    requests: u8,
    timeout: bool,
}

async fn serve(conn: &mut pipe.Pipe<512>) -> Ended {
    var buf: [u8; ..256] = []
    var e = Ended { requests: 0, timeout: true }
    let seq: u16 = 1234
    let temp: q<8, 8> = 21.5
    while let Ok(req) = await with_timeout(10.s(), http.read_request(conn, &mut buf)) {
        match (req.method, req.path) {
            (Get, "/") => await http.respond(conn, 200, "text/html", &PAGE),
            (Get, "/temp") => await http.respond_fmt(conn, 200, "application/json",
                "{{\"seq\": {}, \"c\": {}}}", seq, temp),
            (Invalid, _) => await http.refuse(conn, req.error),
            _ => await http.respond(conn, 404, "text/plain", "not found"),
        }
        if !req.keep_alive {
            e.timeout = false
            break
        }
        e.requests += 1
    }
    conn.close()
    e
}

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    var a: pipe.Pipe<512> = pipe.new("GET / HTTP/1.1\r\nHost: mote.local\r\n\r\nGET /temp HTTP/1.1\r\nHost: mote.local\r\n\r\n")
    a.ends(pipe.End.Stall)
    let ea = await serve(&mut a)
    log.info("1: {} requests, {} bytes, timeout {}, closed {}", ea.requests, a.sent as u16, ea.timeout, a.closed)
    var b: pipe.Pipe<512> = pipe.new("GET /nope HTTP/1.1\r\nHost: mote.local\r\nConnection: close\r\n\r\n")
    b.ends(pipe.End.Stall)
    let eb = await serve(&mut b)
    log.info("2: {} requests, {} bytes, timeout {}, closed {}", eb.requests, b.sent as u16, eb.timeout, b.closed)
    var c: pipe.Pipe<512> = pipe.new("GET /temp HTTP/1.1\r\nHost: mote.local\r\n\r\n")
    let ec = await serve(&mut c)
    log.info("3: {} requests, {} bytes, timeout {}, closed {}", ec.requests, c.sent as u16, ec.timeout, c.closed)
    fmt.close(log).leak()
}
