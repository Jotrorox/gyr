// std.http's response writers under `mote test` (docs/http.md §8): the
// bytes each puts on the stream, written out by hand from RFC 9112, and
// in how many writes.
use std.http
use std.str
use std.test.pipe

#[test]
fn respond_is_one_write() {
    var conn: pipe.Pipe<160> = pipe.new("")
    http.respond(&mut conn, 200, "text/html", "<p>hi</p>").block()
    assert(str.eq(conn.output(),
        "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 9\r\n\r\n<p>hi</p>"))
    assert(conn.writes == 1)
}

// doc.pdf's web server: respond_fmt(&mut conn, 200, "application/json",
// "{{\"seq\": {}, \"c\": {}}}", latest.get().seq, latest.get().temp), for
// sample 1234 at 21.5 degrees (a q<8,8>: three decimals).
#[test]
fn respond_fmt_json() {
    var conn: pipe.Pipe<160> = pipe.new("")
    let seq: u16 = 1234
    let temp: q<8, 8> = 21.5
    http.respond_fmt(&mut conn, 200, "application/json", "{{\"seq\": {}, \"c\": {}}}", seq, temp).block()
    assert(str.eq(conn.output(),
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 26\r\n\r\n{\"seq\": 1234, \"c\": 21.500}"))
    assert(conn.writes == 1)
}

#[test]
fn respond_fmt_below_zero() {
    var conn: pipe.Pipe<160> = pipe.new("")
    let seq: u16 = 65535
    let temp: q<8, 8> = -10.25
    http.respond_fmt(&mut conn, 200, "application/json", "{{\"seq\": {}, \"c\": {}}}", seq, temp).block()
    assert(str.eq(conn.output(),
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 28\r\n\r\n{\"seq\": 65535, \"c\": -10.250}"))
}

const PAGE: [u8; 100] = "<!doctype html><title>mote</title><p>0123456789 0123456789 0123456789 0123456789 0123456789 0123</p>"

// A body that does not fit behind the head in its buffer goes out as it
// is, from where it lies: two writes, no copy.
#[test]
fn a_long_body_is_a_second_write() {
    var conn: pipe.Pipe<200> = pipe.new("")
    http.respond(&mut conn, 404, "text/html", &PAGE).block()
    assert(conn.writes == 2 && conn.sent == 72 + 100)   // a head of 24 + 25 + 21 + 2 bytes
    assert(str.starts_with(conn.output(),
        "HTTP/1.1 404 Not Found\r\nContent-Type: text/html\r\nContent-Length: 100\r\n\r\n<!doctype html>"))
    assert(str.ends_with(conn.output(), "0123</p>"))
}

#[test]
fn respond_with_lines_and_without_type() {
    var conn: pipe.Pipe<160> = pipe.new("")
    http.respond_with(&mut conn, 302, "", "Location: /\r\n", "").block()
    assert(str.eq(conn.output(), "HTTP/1.1 302 Found\r\nContent-Length: 0\r\nLocation: /\r\n\r\n"))
    assert(conn.writes == 1)
}

#[test]
fn a_status_without_a_reason() {
    var conn: pipe.Pipe<160> = pipe.new("")
    http.respond(&mut conn, 299, "text/plain", "x").block()
    assert(str.eq(conn.output(), "HTTP/1.1 299 \r\nContent-Type: text/plain\r\nContent-Length: 1\r\n\r\nx"))
}

// A content type that leaves no room for the head in HEAD_MAX bytes: the
// response is a 500, not a broken head.
#[test]
fn a_head_that_does_not_fit_is_a_500() {
    var conn: pipe.Pipe<160> = pipe.new("")
    http.respond(&mut conn, 200,
        "text/x-0123456789-0123456789-0123456789-0123456789-0123456789-0123456789-0123456789-0123456789-0123456789",
        "x").block()
    assert(str.eq(conn.output(),
        "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"))
}

#[test]
fn refuse_answers_the_error_and_closes() {
    var conn: pipe.Pipe<160> = pipe.new("")
    http.refuse(&mut conn, http.Error.Syntax).block()
    assert(str.eq(conn.output(),
        "HTTP/1.1 400 Bad Request\r\nContent-Type: text/plain\r\nContent-Length: 11\r\nConnection: close\r\n\r\nBad Request"))
    conn.clear()
    http.refuse(&mut conn, http.Error.HeadTooLarge).block()
    assert(str.starts_with(conn.output(), "HTTP/1.1 431 Request Header Fields Too Large\r\n"))
    conn.clear()
    http.refuse(&mut conn, http.Error.Version).block()
    assert(str.starts_with(conn.output(), "HTTP/1.1 505 HTTP Version Not Supported\r\n"))
    conn.clear()
    http.refuse(&mut conn, http.Error.Closed).block()   // nobody to answer
    http.refuse(&mut conn, http.Error.None).block()
    assert(conn.sent == 0)
}

const ALPHABET: [u8; 26] = "abcdefghijklmnopqrstuvwxyz"
const LONG: [u8; 50] = "01234567890123456789012345678901234567890123456789"

// A body of unknown length (RFC 9112 §7.1): each chunk is its length in
// hexadecimal, CR LF, the data, CR LF; a chunk of length zero ends it.
#[test]
fn chunked() {
    var conn: pipe.Pipe<256> = pipe.new("")
    http.begin_chunked(&mut conn, 200, "text/plain").block()
    http.chunk(&mut conn, "hello").block()
    http.chunk(&mut conn, "").block()            // no chunk: an empty one would be the end
    http.chunk(&mut conn, &ALPHABET).block()
    http.chunk_fmt(&mut conn, "n = {}", 7 as u8).block()
    http.chunk(&mut conn, &LONG).block()         // too long for the chunk's buffer: three writes
    http.end_chunked(&mut conn).block()
    assert(str.eq(conn.output(),
        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n1a\r\nabcdefghijklmnopqrstuvwxyz\r\n5\r\nn = 7\r\n32\r\n01234567890123456789012345678901234567890123456789\r\n0\r\n\r\n"))
    assert(conn.writes == 1 + 1 + 1 + 1 + 3 + 1)
}

// A stream that fails takes the response with it, without a trap: the
// next read_request is where the server learns of it.
#[test]
fn writes_to_a_reset_stream() {
    var conn: pipe.Pipe<16> = pipe.new("")
    conn.ends(pipe.End.Reset)
    http.respond(&mut conn, 200, "text/plain", "ok").block()
    var buf: [u8; ..64] = []
    let req = http.read_request(&mut conn, &mut buf).block()
    assert(match req.error { http.Error.Closed => true, _ => false })
}
