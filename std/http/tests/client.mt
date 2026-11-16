// std.http's client under `mote test` (docs/http.md §8): the bytes a
// request is, and what read_response makes of a response whose body comes
// by its length, in chunks, or up to the end of the stream.
use std.http
use std.http.{Get, Post}
use std.str
use std.test.pipe

#[test]
fn a_get_request() {
    var conn: pipe.Pipe<160> = pipe.new("")
    http.request(&mut conn, Get, "example.org", "/temp?unit=c", "", "").block()
    assert(str.eq(conn.output(), "GET /temp?unit=c HTTP/1.1\r\nHost: example.org\r\n\r\n"))
    assert(conn.writes == 1)
}

#[test]
fn a_post_request() {
    var conn: pipe.Pipe<160> = pipe.new("")
    http.request(&mut conn, Post, "h", "/led", "text/plain", "on").block()
    assert(str.eq(conn.output(),
        "POST /led HTTP/1.1\r\nHost: h\r\nContent-Type: text/plain\r\nContent-Length: 2\r\n\r\non"))
    conn.clear()
    http.request(&mut conn, Post, "h", "/led", "", "on").block()
    assert(str.eq(conn.output(), "POST /led HTTP/1.1\r\nHost: h\r\nContent-Length: 2\r\n\r\non"))
}

#[test]
fn a_formatted_request() {
    var conn: pipe.Pipe<160> = pipe.new("")
    http.request_fmt(&mut conn, Post, "h", "/v", "application/json", "{{\"v\": {}}}", 3 as u8).block()
    assert(str.eq(conn.output(),
        "POST /v HTTP/1.1\r\nHost: h\r\nContent-Type: application/json\r\nContent-Length: 8\r\n\r\n{\"v\": 3}"))
}

const LONG_PATH: [u8; 130] = "/0123456789/0123456789/0123456789/0123456789/0123456789/0123456789/0123456789/0123456789/0123456789/0123456789/0123456789/01234567"

// A head longer than HEAD_MAX goes out piece by piece, the same bytes.
#[test]
fn a_request_longer_than_the_head_buffer() {
    var conn: pipe.Pipe<256> = pipe.new("")
    http.request(&mut conn, Post, "h", &LONG_PATH, "text/plain", "on").block()
    assert(str.starts_with(conn.output(), "POST /0123456789/"))
    assert(str.ends_with(conn.output(),
        "/01234567 HTTP/1.1\r\nHost: h\r\nContent-Type: text/plain\r\nContent-Length: 2\r\n\r\non"))
    // "POST ", the path, 17 + 1 + 16 + 10 + 23 bytes up to the blank line, the body
    // five writes for the first line and Host, one for the rest and the body
    assert(conn.sent == 5 + 130 + 67 + 2 && conn.writes == 6)
}

#[test]
fn a_response_by_its_length() {
    var conn: pipe.Pipe<8> = pipe.new("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 5\r\n\r\nhello", chunk = 4)
    var buf: [u8; ..128] = []
    let resp = http.read_response(&mut conn, &mut buf).block()
    assert(resp.status == 200 && resp.keep_alive && resp.minor == 1)
    assert(str.eq(resp.body, "hello"))
    match resp.headers.get("content-type") {
        Some(v) => assert(str.eq(v, "text/plain")),
        None => assert(false),
    }
}

fn chunked_body(chunk: usize) {
    var conn: pipe.Pipe<8> = pipe.new("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n1A;ext=1\r\nabcdefghijklmnopqrstuvwxyz\r\n0\r\nX-Trailer: 1\r\n\r\n", chunk = chunk)
    var buf: [u8; ..128] = []
    let resp = http.read_response(&mut conn, &mut buf).block()
    assert(resp.status == 200 && resp.keep_alive)
    assert(str.eq(resp.body, "helloabcdefghijklmnopqrstuvwxyz"))
}

// What chunk() writes, read back: the data of the chunks, joined, however
// the stream cuts it.
#[test]
fn a_chunked_response() {
    chunked_body(0)
    chunked_body(1)
    chunked_body(7)
}

// 110 bytes of chunked coding for 62 of data, in a buffer that holds 96
// behind a head of 47: the data moves down as it is decoded, so it fits.
#[test]
fn a_chunked_body_is_decoded_in_place() {
    var conn: pipe.Pipe<8> = pipe.new("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1a\r\nabcdefghijklmnopqrstuvwxyz\r\n1a\r\nABCDEFGHIJKLMNOPQRSTUVWXYZ\r\na\r\n0123456789\r\n0\r\n\r\n", chunk = 16)
    var buf: [u8; ..147] = []
    let resp = http.read_response(&mut conn, &mut buf).block()
    assert(resp.status == 200)
    assert(str.eq(resp.body, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"))
}

#[test]
fn a_response_up_to_the_close() {
    var conn: pipe.Pipe<8> = pipe.new("HTTP/1.0 200 OK\r\n\r\nuntil the end", chunk = 6)
    var buf: [u8; ..64] = []
    let resp = http.read_response(&mut conn, &mut buf).block()
    assert(resp.status == 200 && !resp.keep_alive && resp.minor == 0)
    assert(str.eq(resp.body, "until the end"))
}

#[test]
fn interim_and_bodiless_responses() {
    var conn: pipe.Pipe<8> = pipe.new("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n")
    var buf: [u8; ..96] = []
    let resp = http.read_response(&mut conn, &mut buf).block()
    assert(resp.status == 204 && resp.body.len() == 0 && !resp.keep_alive)
    // a status line without a reason, and not even its blank
    var conn2: pipe.Pipe<8> = pipe.new("HTTP/1.1 304\r\nETag: \"a\"\r\n\r\n")
    var buf2: [u8; ..96] = []
    let r2 = http.read_response(&mut conn2, &mut buf2).block()
    assert(r2.status == 304 && r2.keep_alive)
}

fn fails(input: &flash [u8]) -> u16 {
    var conn: pipe.Pipe<8> = pipe.new(input, chunk = 5)
    var buf: [u8; ..64] = []
    let resp = http.read_response(&mut conn, &mut buf).block()
    assert(resp.status == 0 && !resp.keep_alive && resp.body.len() == 0)
    match resp.error {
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
fn what_is_no_response() {
    assert(fails("") == 0)
    assert(fails("HTTP/1.1 20 OK\r\n\r\n") == 400)
    assert(fails("HTTP/1.1 200OK\r\n\r\n") == 400)
    assert(fails("ICY 200 OK\r\n\r\n") == 400)
    assert(fails("HTTP/2.0 200 OK\r\n\r\n") == 505)
    assert(fails("HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\nshort") == 400)
    assert(fails("HTTP/1.1 200 OK\r\nContent-Length: 90\r\n\r\n") == 413)
    assert(fails("HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\n\r\n") == 501)
    assert(fails("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nxyz\r\n") == 400)
    assert(fails("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhelloXX0\r\n\r\n") == 400)
    assert(fails("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhel") == 400)
    assert(fails("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n40\r\n") == 413)
    assert(fails("HTTP/1.1 200 OK\r\nX-Long: 0123456789012345678901234567890123456789012345\r\n\r\n") == 431)
}
