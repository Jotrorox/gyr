// std.http's request reader under `mote test` (docs/http.md §8): what it
// parses, as views, and what it makes of the stream around a request;
// the corpus of test/http/ is the long list of requests.
use std.http
use std.http.{Get, Invalid, Options, Post}
use std.str
use std.test.pipe

fn is(m: http.Method, want: http.Method) -> bool {
    match (m, want) {
        (Get, Get) | (Post, Post) | (Options, Options) | (Invalid, Invalid) => true,
        _ => false,
    }
}

fn why(e: http.Error) -> u16 {
    match e {
        http.Error.None => 1,
        http.Error.Closed => 0,
        http.Error.Syntax => 400,
        http.Error.HeadTooLarge => 431,
        http.Error.UriTooLong => 414,
        http.Error.BodyTooLarge => 413,
        http.Error.Version => 505,
        http.Error.Encoding => 501,
    }
}

#[test]
fn a_get() {
    var conn: pipe.Pipe<8> = pipe.new("GET /temp?unit=c HTTP/1.1\r\nHost: mote.local\r\nAccept: */*\r\n\r\n")
    var buf: [u8; ..128] = []
    let req = http.read_request(&mut conn, &mut buf).block()
    assert(is(req.method, Get) && why(req.error) == 1)
    assert(str.eq(req.path, "/temp"))
    assert(str.eq(req.query, "unit=c"))
    assert(req.keep_alive && req.minor == 1 && req.content_length == 0 && req.body.len() == 0)
    match req.headers.get("host") {
        Some(v) => assert(str.eq(v, "mote.local")),
        None => assert(false),
    }
    assert(req.headers.get("cookie").is_none())
}

#[test]
fn header_names_in_either_case_and_values_trimmed() {
    var conn: pipe.Pipe<8> = pipe.new("GET / HTTP/1.1\r\nHOST:x\r\nX-Pad: \t a b \t\r\n\r\n")
    var buf: [u8; ..128] = []
    let req = http.read_request(&mut conn, &mut buf).block()
    match req.headers.get("x-pad") {
        Some(v) => assert(str.eq(v, "a b")),
        None => assert(false),
    }
    // the lines one by one, names as sent
    var pos: usize = 0
    var n: u8 = 0
    while let Some(f) = req.headers.at(pos) {
        if n == 0 { assert(str.eq(f.name, "HOST") && str.eq(f.value, "x")) }
        if n == 1 { assert(str.eq(f.name, "X-Pad")) }
        n += 1
        pos = f.next
    }
    assert(n == 2)
}

#[test]
fn a_post_with_its_body_a_byte_a_read() {
    var conn: pipe.Pipe<8> = pipe.new("POST /led HTTP/1.1\r\nHost: x\r\nContent-Type: text/plain\r\nContent-Length: 5\r\n\r\non=1\n", chunk = 1)
    var buf: [u8; ..128] = []
    let req = http.read_request(&mut conn, &mut buf).block()
    assert(is(req.method, Post) && str.eq(req.path, "/led") && req.query.len() == 0)
    assert(req.content_length == 5 && str.eq(req.body, "on=1\n"))
    assert(conn.reads == 81)   // a read a byte: 76 of the head, 5 of the body
}

#[test]
fn keep_alive_by_version_and_connection() {
    var buf: [u8; ..128] = []
    var a: pipe.Pipe<8> = pipe.new("GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n")
    assert(!http.read_request(&mut a, &mut buf).block().keep_alive)
    var buf2: [u8; ..128] = []
    var b: pipe.Pipe<8> = pipe.new("GET / HTTP/1.0\r\n\r\n")
    let r = http.read_request(&mut b, &mut buf2).block()
    assert(is(r.method, Get) && !r.keep_alive && r.minor == 0)
    var buf3: [u8; ..128] = []
    var c: pipe.Pipe<8> = pipe.new("GET / HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\n")
    assert(http.read_request(&mut c, &mut buf3).block().keep_alive)
    var buf4: [u8; ..128] = []
    var d: pipe.Pipe<8> = pipe.new("GET / HTTP/1.1\r\nHost: x\r\nConnection: TE, Close\r\n\r\n")
    assert(!http.read_request(&mut d, &mut buf4).block().keep_alive)
}

// Three requests that came in one segment: the bytes behind a request
// stay in the buffer and are the next call's, and the peer's close after
// the last is Error.Closed.
#[test]
fn requests_behind_each_other() {
    var conn: pipe.Pipe<8> = pipe.new("GET /a HTTP/1.1\r\nHost: x\r\n\r\nPOST /b HTTP/1.1\r\nHost: x\r\nContent-Length: 2\r\n\r\nhiGET /c HTTP/1.1\r\nHost: x\r\n\r\n")
    var buf: [u8; ..128] = []
    var n: u8 = 0
    loop {
        let req = http.read_request(&mut conn, &mut buf).block()
        if is(req.method, Invalid) {
            assert(why(req.error) == 0 && !req.keep_alive)
            break
        }
        if n == 0 { assert(is(req.method, Get) && str.eq(req.path, "/a")) }
        if n == 1 { assert(is(req.method, Post) && str.eq(req.path, "/b") && str.eq(req.body, "hi")) }
        if n == 2 { assert(is(req.method, Get) && str.eq(req.path, "/c")) }
        n += 1
    }
    assert(n == 3)
    assert(conn.reads == 2)   // all three in the first read; the second finds the end
}

#[test]
fn empty_lines_before_a_request_are_skipped() {
    var conn: pipe.Pipe<8> = pipe.new("\r\n\r\nGET /x HTTP/1.1\r\nHost: x\r\n\r\n", chunk = 3)
    var buf: [u8; ..64] = []
    let req = http.read_request(&mut conn, &mut buf).block()
    assert(is(req.method, Get) && str.eq(req.path, "/x"))
}

#[test]
fn absolute_form_and_asterisk() {
    var conn: pipe.Pipe<8> = pipe.new("GET http://mote.local:80/temp?x HTTP/1.1\r\nHost: mote.local\r\n\r\nOPTIONS * HTTP/1.1\r\nHost: x\r\n\r\n")
    var buf: [u8; ..128] = []
    let a = http.read_request(&mut conn, &mut buf).block()
    assert(is(a.method, Get) && str.eq(a.path, "/temp") && str.eq(a.query, "x"))
    let b = http.read_request(&mut conn, &mut buf).block()
    assert(is(b.method, Options) && str.eq(b.path, "*"))
}

fn refused(input: &flash [u8], size: u16) -> u16 {
    var conn: pipe.Pipe<8> = pipe.new(input, chunk = 5)
    var small: [u8; ..48] = []
    var big: [u8; ..256] = []
    let req = if size == 48 {
        http.read_request(&mut conn, &mut small).block()
    } else {
        http.read_request(&mut conn, &mut big).block()
    }
    assert(is(req.method, Invalid) && !req.keep_alive && req.path.len() == 0 && req.body.len() == 0)
    why(req.error)
}

#[test]
fn what_is_no_request() {
    assert(refused("", 256) == 0)                                              // closed at once
    assert(refused("\r\n", 256) == 0)                                          // nothing but an empty line
    assert(refused("GET / HTTP/1.1\r\nHost: x\r\n", 256) == 400)               // cut short
    assert(refused("GET / HTTP/1.1\nHost: x\n\n", 256) == 400)                 // bare LF
    assert(refused("GET  / HTTP/1.1\r\nHost: x\r\n\r\n", 256) == 400)          // two spaces
    assert(refused("GET / HTTP/1.1\r\n\r\n", 256) == 400)                      // 1.1 without Host
    assert(refused("GET / HTTP/1.1\r\nHost: x\r\nHost: y\r\n\r\n", 256) == 400)
    assert(refused("GET / HTTP/1.1\r\nHost : x\r\n\r\n", 256) == 400)          // a blank before the colon
    assert(refused("GET / HTTP/1.1\r\nHost: x\r\n folded\r\n\r\n", 256) == 400)
    assert(refused("GET / HTTP/2.0\r\nHost: x\r\n\r\n", 256) == 505)
    assert(refused("GET / HTTQ/1.1\r\nHost: x\r\n\r\n", 256) == 400)
    assert(refused("POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n", 256) == 501)
    assert(refused("POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nab", 256) == 400)
    assert(refused("POST / HTTP/1.1\r\nHost: x\r\nContent-Length: -1\r\n\r\n", 256) == 400)
    assert(refused("POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 4\r\n\r\nab", 256) == 400)   // body cut short
}

#[test]
fn what_does_not_fit_the_buffer() {
    // a buffer of 48 bytes holds 44: the reader's state is its last 4
    assert(refused("GET /0123456789012345678901234567890123456789 HTTP/1.1\r\nHost: x\r\n\r\n", 48) == 414)
    assert(refused("GET / HTTP/1.1\r\nHost: x\r\nX-Long: 0123456789012345678901234567890123456789\r\n\r\n", 48) == 431)
    assert(refused("POST / HTTP/1.0\r\nContent-Length: 9\r\n\r\n123456789", 48) == 413)   // 38 + 9
    // 48 bytes of request in a buffer of 52: it fits exactly
    var conn: pipe.Pipe<8> = pipe.new("POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\n\r\n1")
    var buf: [u8; ..52] = []
    let req = http.read_request(&mut conn, &mut buf).block()
    assert(is(req.method, Post) && str.eq(req.body, "1"))
    // and in one of 51 its body does not
    var conn2: pipe.Pipe<8> = pipe.new("POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\n\r\n1")
    var buf2: [u8; ..51] = []
    assert(why(http.read_request(&mut conn2, &mut buf2).block().error) == 413)
}

#[test]
fn a_reset_stream_is_closed() {
    var conn: pipe.Pipe<8> = pipe.new("GET / HT")
    conn.ends(pipe.End.Reset)
    var buf: [u8; ..64] = []
    let req = http.read_request(&mut conn, &mut buf).block()
    assert(is(req.method, Invalid) && why(req.error) == 0)
}
