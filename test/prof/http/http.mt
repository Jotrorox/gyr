// mote: check --host macos-aarch64
// The HTTP server of docs/prof.md §7: test/os/http's serve lines
// (test/http/gate/net.mt's, unchanged: run.sh compares them), under load
// from CLIENTS client tasks of the same program, each making REQUESTS
// requests for /temp over one keep-alive connection, one at a time, over
// the loopback interface. test/prof/run.sh profiles it and looks for the
// serve instances and the wait call in the tasks section. The page is the
// gate's file, as test/os/http's.
use exec.full.{with_timeout, Watch}
use net
use os.signal
use std.http
use std.http.{Get, Invalid}

const PAGE: [u8] = comptime io.read_bytes("../../http/gate/index.html")
const REQUESTS: u32 = 15000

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

// REQUESTS requests on one connection, each response read to its body's
// closing brace; the requests answered.
#[pool(8)]
async fn client(port: u16) -> u32 {
    var s = (await net.connect(net.ip(127, 0, 0, 1), port)).unwrap()
    var buf: [u8; 512] = [0; 512]
    var done: u32 = 0
    while done < REQUESTS {
        (await s.write_all("GET /temp HTTP/1.1\r\nHost: mote.local\r\n\r\n")).unwrap()
        var whole = false
        while !whole {
            let n = (await s.read(&mut buf)).unwrap()
            if n == 0 {
                s.close()
                return done
            }
            whole = buf[n - 1] == 125   // '}'
        }
        done += 1
    }
    s.close()
    done
}

async fn main() -> u8 {
    latest.set(Sample { seq: 7, temp: 21.5 })
    var port = 20000 + (signal.id() % 20000) as u16
    var l = net.listen(port, 64)
    while l.is_err() {
        port += 1
        l = net.listen(port, 64)
    }
    let _ = spawn server(l.unwrap())
    let h1 = await spawn client(port)
    let h2 = await spawn client(port)
    let h3 = await spawn client(port)
    let h4 = await spawn client(port)
    let h5 = await spawn client(port)
    let h6 = await spawn client(port)
    let h7 = await spawn client(port)
    let h8 = await spawn client(port)
    let total = await h1 + await h2 + await h3 + await h4 + await h5 + await h6 + await h7 + await h8
    if total == 8 * REQUESTS { 0 } else { 1 }
}
