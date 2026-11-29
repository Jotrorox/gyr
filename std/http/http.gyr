// std.http: HTTP/1.1 over a std.stream.Stream (docs/http.md; doc.pdf:
// "http/ HTTP/1.1 request views, response writer, keep-alive; server +
// client (2)"). No router and no middleware: `match` on (method, path) is
// the router.
//
//     async fn serve(var conn: net.TcpStream) {
//         var buf: [u8; ..1024] = []
//         while let Ok(req) = await with_timeout(10.s(), http.read_request(&mut conn, &mut buf)) {
//             match (req.method, req.path) {
//                 (Get, "/")     => await http.respond(&mut conn, 200, "text/html", PAGE),
//                 (Get, "/temp") => await http.respond_fmt(&mut conn, 200, "application/json",
//                                       "{{\"seq\": {}, \"c\": {}}}", seq, temp),
//                 (Invalid, _)   => await http.refuse(&mut conn, req.error),
//                 _              => await http.respond(&mut conn, 404, "text/plain", "not found"),
//             }
//             if !req.keep_alive { break }
//         }
//         conn.close()
//     }
//
// A request is read into the task's buffer and parsed into views over it:
// the path, the query, the header lines and the body are slices of buf,
// and nothing is copied or allocated. The buffer is the reader's from the
// first call on: it fills the array to its capacity and keeps its own
// state in the last STATE bytes, so a request (head and body) may take
// N - STATE bytes.
use fmt
use std.str
use std.stream.Stream

// ---- requests ---------------------------------------------------------------

// A request's method. Other is a method this list does not name; Invalid
// is no request at all: req.error says why.
pub enum Method { Get, Head, Post, Put, Delete, Patch, Options, Other, Invalid }

// The methods as names a pattern can use: `use std.http.{Get, Post}`, then
// `(Get, "/")`.
pub const Get: Method = Method.Get
pub const Head: Method = Method.Head
pub const Post: Method = Method.Post
pub const Put: Method = Method.Put
pub const Delete: Method = Method.Delete
pub const Patch: Method = Method.Patch
pub const Options: Method = Method.Options
pub const Other: Method = Method.Other
pub const Invalid: Method = Method.Invalid

// Why read_request or read_response has no message to give.
pub enum Error {
    None,            // there is one
    Closed,          // the peer closed, or the stream failed, between two messages
    Syntax,          // not HTTP/1.x as RFC 9112 writes it, or cut short            (400)
    HeadTooLarge,    // the head does not fit the buffer                            (431)
    UriTooLong,      // not even the request line does                              (414)
    BodyTooLarge,    // head and body do not fit the buffer                         (413)
    Version,         // HTTP, but not 1.x                                           (505)
    Encoding,        // a Transfer-Encoding the reader does not decode              (501)
}

// The header lines of a message, a view: `req.headers.get("Host")`.
pub struct Headers { lines: &[u8] }

// One header line: its name as sent, and its value without the blanks
// around it.
pub struct Field {
    pub name: &[u8],
    pub value: &[u8],
    pub next: usize,    // the offset of the line after it, for at()
}

// A request, as views over the buffer it was read into. It borrows the
// buffer: the next read_request ends its life.
pub struct Request {
    pub method: Method,
    pub path: &[u8],              // "/temp" of "/temp?unit=c", as sent (not percent-decoded)
    pub query: &[u8],             // "unit=c"; empty without a '?'
    pub headers: Headers,
    pub body: &[u8],              // content_length bytes
    pub content_length: usize,
    pub keep_alive: bool,         // the connection stays open after the response
    pub minor: u8,                // HTTP/1.minor
    pub error: Error,             // Error.None unless method is Invalid
}

// The bytes at the end of the buffer where the reader keeps, between two
// calls, how long the last message was and how many bytes were read (two
// u16, little-endian): what is beyond the message is the start of the
// next one, which a client may send before it has the response.
pub const STATE: usize = 4

// The largest buffer the state's u16 can describe.
const CAP_MAX: usize = 65535

// What the head of a message says, as offsets into the buffer.
struct Parsed {
    error: Error,
    method: Method,
    status: u16,         // a response's
    minor: u8,
    path: usize,
    path_end: usize,
    query: usize,
    query_end: usize,
    lines: usize,        // the header lines: from the end of the first line
    lines_end: usize,    // to the blank line
    length: usize,       // Content-Length, 0 without one
    has_length: bool,
    chunked: bool,       // a response's Transfer-Encoding: chunked
    close: bool,         // Connection: close
    keep: bool,          // Connection: keep-alive
    hosts: u8,           // Host lines
}

fn no_head(e: Error) -> Parsed {
    Parsed {
        error: e,
        method: Method.Invalid,
        status: 0,
        minor: 1,
        path: 0,
        path_end: 0,
        query: 0,
        query_end: 0,
        lines: 0,
        lines_end: 0,
        length: 0,
        has_length: false,
        chunked: false,
        close: false,
        keep: false,
        hosts: 0,
    }
}

// RFC 9110 §5.6.2: a token's characters, what a method and a header name
// are made of.
fn tchar(c: u8) -> bool {
    if c <= 32 || c >= 127 { return false }
    match c {
        34 | 40 | 41 | 44 | 47 | 58 | 59 | 60 | 61 | 62 | 63 | 64 | 91 | 92 | 93 | 123 | 125 => false,
        _ => true,
    }
}

fn digit(c: u8) -> bool { c >= 48 && c <= 57 }

// a against the lower-case word w, letters of either case.
fn is_word(a: &[u8], w: &flash [u8]) -> bool {
    if a.len() != w.len() { return false }
    var i: usize = 0
    while i < a.len() {
        var c = a[i]
        if c >= 65 && c <= 90 { c += 32 }
        if c != w[i] { return false }
        i += 1
    }
    true
}

// s without the spaces and tabs at its ends (RFC 9110's OWS).
fn ows(s: &[u8]) -> &[u8] {
    var lo: usize = 0
    var hi = s.len()
    while lo < hi && (s[lo] == 32 || s[lo] == 9) { lo += 1 }
    while hi > lo && (s[hi - 1] == 32 || s[hi - 1] == 9) { hi -= 1 }
    &s[lo..hi]
}

// Whether the comma-separated list s names the word w.
fn lists(s: &[u8], w: &flash [u8]) -> bool {
    var at: usize = 0
    var i: usize = 0
    while i <= s.len() {
        if i == s.len() || s[i] == 44 {
            if is_word(ows(&s[at..i]), w) { return true }
            at = i + 1
        }
        i += 1
    }
    false
}

// The index of the first b in s from `start` on, or s.len().
fn find(s: &[u8], start: usize, b: u8) -> usize {
    var i = start
    while i < s.len() && s[i] != b { i += 1 }
    i
}

// The empty lines before a message (RFC 9112 §2.2: a reader ignores
// them): the offset of the first byte that is none of theirs.
fn blank_lines(b: &[u8]) -> usize {
    var i: usize = 0
    while i + 1 < b.len() && b[i] == 13 && b[i + 1] == 10 { i += 2 }
    i
}

// Looks for the end of the head in b, from `start` on: Ok(n) when b[0..n]
// ends with the blank line, Ok(0) when it is not all there yet, Err when
// a line does not end in CR LF (a bare LF, or a CR before anything else),
// which no later byte can mend.
fn head_end(b: &[u8], start: usize) -> Result<usize, Error> {
    var i = start
    while i < b.len() {
        let c = b[i]
        if c == 10 {
            if i == 0 || b[i - 1] != 13 { return Err(Error.Syntax) }
            if i >= 3 && b[i - 2] == 10 { return Ok(i + 1) }
        } else if i > 0 && b[i - 1] == 13 {
            return Err(Error.Syntax)
        }
        i += 1
    }
    Ok(0)
}

// The methods the reader names, each with a blank behind it, in the order
// of Method.
const METHODS: [u8] = "GET HEAD POST PUT DELETE PATCH OPTIONS "

fn method_of(m: &[u8]) -> Method {
    var k: u8 = 0          // which name
    var i: usize = 0       // how much of it m has matched
    var same = true
    for c in METHODS {
        if c != 32 {
            if i >= m.len() || m[i] != c { same = false }
            i += 1
            continue
        }
        if same && i == m.len() && i > 0 {
            return match k {
                0 => Method.Get,
                1 => Method.Head,
                2 => Method.Post,
                3 => Method.Put,
                4 => Method.Delete,
                5 => Method.Patch,
                _ => Method.Options,
            }
        }
        k += 1
        i = 0
        same = true
    }
    Method.Other
}

// "HTTP/1.x": its minor version (0, or 1 for any later one, which is
// 1.1's syntax), or why it is none.
fn version(v: &[u8]) -> Result<u8, Error> {
    match v {
        [72, 84, 84, 80, 47, major, 46, minor] => {
            if !digit(major) || !digit(minor) { return Err(Error.Syntax) }
            if major != 49 { return Err(Error.Version) }
            Ok(if minor == 48 { 0 } else { 1 })
        }
        _ => Err(Error.Syntax),
    }
}

// The request line l, at offset base of the buffer (RFC 9112 §3): method
// SP target SP version, one pass over its bytes.
fn request_line(l: &[u8], base: usize, h: &mut Parsed) {
    h.error = Error.Syntax
    var sp1: usize = 0
    var sp2: usize = 0
    var part: u8 = 0
    var pos: usize = 0
    for c in l {
        if part == 0 {
            if c == 32 {
                sp1 = pos
                part = 1
            } else if !tchar(c) {
                return
            }
        } else if part == 1 {
            if c == 32 {
                sp2 = pos
                part = 2
            } else if c < 33 || c == 127 {
                return
            }
        }
        pos += 1
    }
    // a method, a target and a version, none empty
    if part != 2 || sp1 == 0 || sp2 == sp1 + 1 { return }
    match version(&l[sp2 + 1..l.len()]) {
        Ok(m) => { h.minor = m }
        Err(e) => {
            h.error = e
            return
        }
    }
    // the target: origin-form, absolute-form (its path is what is kept),
    // or the asterisk
    let t = &l[sp1 + 1..sp2]
    var p: usize = 0
    if t[0] != 47 && !(t.len() == 1 && t[0] == 42) {
        if t.len() <= 7 || !is_word(&t[0..7], "http://") { return }
        p = find(t, 7, 47)
    }
    let q = find(t, p, 63)
    let t0 = base + sp1 + 1
    h.path = t0 + p
    h.path_end = t0 + q
    h.query = if q < t.len() { t0 + q + 1 } else { t0 + q }
    h.query_end = t0 + t.len()
    h.method = method_of(&l[0..sp1])
    h.error = Error.None
}

// The status line l (RFC 9112 §4): version SP 3DIGIT [SP reason].
fn status_line(l: &[u8], h: &mut Parsed) {
    h.error = Error.Syntax
    if l.len() < 12 || l[8] != 32 || !digit(l[9]) || !digit(l[10]) || !digit(l[11]) ||
        (l.len() > 12 && l[12] != 32) {
        return
    }
    match version(&l[0..8]) {
        Ok(m) => { h.minor = m }
        Err(e) => {
            h.error = e
            return
        }
    }
    h.status = (l[9] - 48) as u16 * 100 + (l[10] - 48) as u16 * 10 + (l[11] - 48) as u16
    if h.status >= 100 { h.error = Error.None }
}

// A Content-Length: digits and nothing else. A number beyond any buffer
// stays beyond it (it is not counted on once it is past CAP_MAX).
fn length(v: &[u8]) -> Option<usize> {
    if v.len() == 0 { return None }
    var n: usize = 0
    for c in v {
        if !digit(c) { return None }
        if n <= CAP_MAX { n = n * 10 + (c - 48) as usize }
    }
    Some(n)
}

// One header line (RFC 9112 §5): name ":" OWS value OWS, the name a token
// right before the colon, the value without control characters. What the
// reader itself needs is noted in h.
fn header_line(l: &[u8], h: &mut Parsed) {
    var colon = l.len()
    var pos: usize = 0
    for c in l {
        if colon == l.len() {
            // the name: no blank in it or before the colon; a folded line
            // starts with one
            if c == 58 {
                colon = pos
            } else if !tchar(c) {
                h.error = Error.Syntax
                return
            }
        } else if (c < 32 && c != 9) || c == 127 {
            h.error = Error.Syntax
            return
        }
        pos += 1
    }
    if colon == 0 || colon == l.len() {
        h.error = Error.Syntax
        return
    }
    let name = &l[0..colon]
    let v = ows(&l[colon + 1..l.len()])
    if is_word(name, "content-length") {
        match length(v) {
            Some(n) => {
                if h.has_length && h.length != n { h.error = Error.Syntax }
                h.length = n
                h.has_length = true
            }
            None => { h.error = Error.Syntax }
        }
    } else if is_word(name, "transfer-encoding") {
        // the last coding must be chunked (RFC 9112 §6.1); the reader
        // decodes that one alone
        if h.chunked || !is_word(v, "chunked") { h.error = Error.Encoding }
        h.chunked = true
    } else if is_word(name, "connection") {
        if lists(v, "close") { h.close = true }
        if lists(v, "keep-alive") { h.keep = true }
    } else if is_word(name, "host") {
        h.hosts += 1
    }
}

// The head b[at..end] (end: past its blank line) of a request, or of a
// response.
fn parse_head(b: &[u8], at: usize, end: usize, response: bool) -> Parsed {
    var h = no_head(Error.None)
    let eol = find(&b[0..end], at, 13)
    if response { status_line(&b[at..eol], &mut h) } else { request_line(&b[at..eol], at, &mut h) }
    h.lines = eol + 2
    h.lines_end = end - 2
    var ls = h.lines
    while ls < h.lines_end {
        match h.error {
            Error.None => {}
            _ => return h,
        }
        let le = find(&b[0..end], ls, 13)
        header_line(&b[ls..le], &mut h)
        ls = le + 2
    }
    match h.error {
        Error.None => {}
        _ => return h,
    }
    if h.chunked && h.has_length {
        h.error = Error.Syntax   // RFC 9112 §6.3: a message with both is refused
    } else if response {} else if h.chunked {
        h.error = Error.Encoding   // a request's body comes with its length
    } else if h.hosts > 1 || (h.hosts == 0 && h.minor == 1) {
        h.error = Error.Syntax   // RFC 9112 §3.2: one Host in a 1.1 request
    }
    h
}

fn good(e: Error) -> bool {
    match e {
        Error.None => true,
        _ => false,
    }
}

// The reader's state at the end of b: the bytes read beyond the last
// message, moved to the front. Returns how many.
fn carry(b: &mut [u8]) -> usize {
    let n = b.len()
    let used = b[n - 4] as usize | (b[n - 3] as usize) << 8
    let total = b[n - 2] as usize | (b[n - 1] as usize) << 8
    keep(b, 0, 0)
    if total < used || total > n - STATE { return 0 }
    var i: usize = 0
    while used + i < total {
        b[i] = b[used + i]
        i += 1
    }
    i
}

fn keep(b: &mut [u8], used: usize, total: usize) {
    let n = b.len()
    b[n - 4] = used as u8
    b[n - 3] = (used >> 8) as u8
    b[n - 2] = total as u8
    b[n - 1] = (total >> 8) as u8
}

// Which error a buffer full without the end of a head is.
fn too_large(b: &[u8]) -> Error {
    if find(b, 0, 10) == b.len() { Error.UriTooLong } else { Error.HeadTooLarge }
}

// Reads the next request from conn into buf. It always gives a Request:
// one whose method is Invalid when there is none, with the reason in
// error — the peer closed (Error.Closed: nothing to answer), or sent
// what refuse() answers. Bytes of a next request that came with this one
// stay in buf for the next call.
pub async fn read_request<T: Stream, N: usize>(conn: &mut T, buf: &mut [u8; ..N]) -> Request {
    while buf.push(0).is_some() {}
    var h = no_head(Error.HeadTooLarge)
    var have: usize = 0
    var at: usize = 0
    var end: usize = 0
    if N >= 16 && N <= CAP_MAX {
        let cap = N - STATE
        have = carry(&mut buf[0..N])
        var scan: usize = 0
        h.error = Error.None
        loop {
            if end == 0 {
                // is the head all there?
                at = blank_lines(&buf[0..have])
                if scan < at { scan = at }
                match head_end(&buf[0..have], scan) {
                    Ok(0) => { scan = if have > at + 3 { have - 3 } else { at } }
                    Ok(e) => {
                        end = e
                        h = parse_head(&buf[0..e], at, e, false)
                        if e + h.length > cap && good(h.error) { h.error = Error.BodyTooLarge }
                    }
                    Err(e) => { h.error = e }
                }
            }
            if !good(h.error) || (end > 0 && have >= end + h.length) { break }
            if have == cap {
                h.error = too_large(&buf[0..have])
                break
            }
            match await conn.read(&mut buf[have..cap]) {
                // the peer closed: between two requests, or inside one
                Ok(0) => { h.error = if end == 0 && have == at { Error.Closed } else { Error.Syntax } }
                Ok(n) => { have += n }
                Err(_) => { h.error = Error.Closed }
            }
        }
    }
    match h.error {
        Error.None => {}
        _ => {
            h = no_head(h.error)
            end = 0
            have = 0
        }
    }
    if N >= STATE { keep(&mut buf[0..N], end + h.length, have) }
    Request {
        method: h.method,
        path: &buf[h.path..h.path_end],
        query: &buf[h.query..h.query_end],
        headers: Headers { lines: &buf[h.lines..h.lines_end] },
        body: &buf[end..end + h.length],
        content_length: h.length,
        keep_alive: end > 0 && (if h.minor == 0 { h.keep && !h.close } else { !h.close }),
        minor: h.minor,
        error: h.error,
    }
}

// The header line at offset pos of the lines (0: the first one), or None
// past the last; its `next` is the offset of the line after it.
//
//     var pos: usize = 0
//     while let Some(f) = req.headers.at(pos) { ...; pos = f.next }
pub fn at(h: &Headers, pos: usize) -> Option<Field> {
    let l = h.lines
    if pos >= l.len() { return None }
    let le = find(l, pos, 13)
    let colon = find(&l[0..le], pos, 58)
    Some(Field { name: &l[pos..colon], value: ows(&l[colon + 1..le]), next: le + 2 })
}

// The value of the first header line named `name`, letters of either
// case; name is a string in lower case ("content-type").
pub fn get(h: &Headers, name: &flash [u8]) -> Option<&[u8]> {
    var pos: usize = 0
    loop {
        match at(h, pos) {
            Some(f) => {
                if is_word(f.name, name) { return Some(f.value) }
                pos = f.next
            }
            None => return None,
        }
    }
}

// ---- responses --------------------------------------------------------------

// The head of a response is made in a buffer of this many bytes, with a
// short body behind it, so that a small response is one write (one
// segment); a status line and content type that do not fit it are sent as
// a 500.
pub const HEAD_MAX: usize = 128

// The longest body respond_fmt, request_fmt and chunk_fmt format: the
// text is cut there.
pub const FMT_MAX: usize = 128

// The status codes a small server sends, each with its reason phrase and
// a line feed behind it.
const REASONS: [u8] = "200OK\n201Created\n204No Content\n301Moved Permanently\n302Found\n304Not Modified\n400Bad Request\n401Unauthorized\n403Forbidden\n404Not Found\n405Method Not Allowed\n408Request Timeout\n413Content Too Large\n414URI Too Long\n431Request Header Fields Too Large\n500Internal Server Error\n501Not Implemented\n503Service Unavailable\n505HTTP Version Not Supported\n"

// The reason phrase of a status code of that list; "" for any other
// (RFC 9112 §4: a client ignores it).
pub fn reason(status: u16) -> &flash [u8] {
    let r = &REASONS
    var at: usize = 0      // where the line starts
    var code: u16 = 0      // its first three bytes as a number
    var i: usize = 0
    for c in r {
        if i - at < 3 {
            code = code * 10 + (c - 48) as u16
        } else if c == 10 {
            if code == status { return &r[at + 3..i] }
            at = i + 1
            code = 0
        }
        i += 1
    }
    &r[0..0]
}

// The head of a response into h: the status line, Content-Type (none for
// an empty ctype), Content-Length or Transfer-Encoding: chunked, the
// caller's lines and the blank line. Returns its length, or 0 when h does
// not hold it.
fn head(h: &mut [u8], status: u16, ctype: &[u8], chunked: bool, lines: &[u8], length: usize) -> usize {
    let typed = ctype.len() > 0
    let n = match fmt.write(h, "HTTP/1.1 {} {}\r\n{}{}{}", status, reason(status),
        if typed { "Content-Type: " } else { "" }, ctype, if typed { "\r\n" } else { "" }) {
        Ok(k) => k,
        Err(_) => return 0,
    }
    let rest = &mut h[n..h.len()]
    let made = if chunked {
        fmt.write(rest, "Transfer-Encoding: chunked\r\n{}\r\n", lines)
    } else {
        fmt.write(rest, "Content-Length: {}\r\n{}\r\n", length, lines)
    }
    match made {
        Ok(k) => n + k,
        Err(_) => 0,
    }
}

// Copies s to h[at..], which holds it. Returns the end.
fn append(h: &mut [u8], at: usize, s: &[u8]) -> usize {
    var n = at
    for b in s {
        h[n] = b
        n += 1
    }
    n
}

// Writes a response: its head, then the body, in one write when the
// head's buffer holds both.
async fn send<T: Stream>(conn: &mut T, status: u16, ctype: &[u8], chunked: bool, lines: &[u8],
    body: &[u8]) {
    var h: [u8; HEAD_MAX] = [0; HEAD_MAX]
    var n = head(&mut h, status, ctype, chunked, lines, body.len())
    if n == 0 {
        _ = await conn.write("HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
    } else if n + body.len() <= HEAD_MAX {
        n = append(&mut h, n, body)
        _ = await conn.write(&h[0..n])
    } else if (await conn.write(&h[0..n])).is_ok() {
        _ = await conn.write(body)
    }
}

// A response: the status line, Content-Type (none for an empty ctype),
// Content-Length and the body. A failed write is not reported: the next
// read_request finds the stream closed.
pub async fn respond<T: Stream>(conn: &mut T, status: u16, ctype: &[u8], body: &[u8]) {
    await send(conn, status, ctype, false, "",
        body)
}

// The same with header lines of the caller's between Content-Length and
// the blank line: whole lines, each with its CR LF ("Location: /\r\n").
pub async fn respond_with<T: Stream>(conn: &mut T, status: u16, ctype: &[u8], lines: &[u8],
    body: &[u8]) {
    await send(conn, status, ctype, false,
        lines, body)
}

// A response whose body is formatted (docs/fmt.md §9): at most FMT_MAX
// bytes of it.
//
//     await http.respond_fmt(&mut conn, 200, "application/json",
//                            "{{\"seq\": {}, \"c\": {}}}", seq, temp)
#[format]
pub async fn respond_fmt<T: Stream>(conn: &mut T, status: u16, ctype: &[u8], body: fmt.Text<128>) {
    await send(conn, status, ctype, false, "",
        body.bytes())
}

// The answer to a request that was none: the status of its error, with
// "Connection: close" (after it the stream's bytes mean nothing). Nothing
// for Error.Closed and Error.None.
pub async fn refuse<T: Stream>(conn: &mut T, e: Error) {
    let status: u16 = match e {
        Error.None | Error.Closed => 0,
        Error.Syntax => 400,
        Error.HeadTooLarge => 431,
        Error.UriTooLong => 414,
        Error.BodyTooLarge => 413,
        Error.Version => 505,
        Error.Encoding => 501,
    }
    if status != 0 {
        await respond_with(conn, status, "text/plain", "Connection: close\r\n", reason(status))
    }
}

// A response whose length is not known when it starts (HTTP/1.1 only):
// the head with Transfer-Encoding: chunked, then chunk() as often as
// there is data, then end_chunked().
pub async fn begin_chunked<T: Stream>(conn: &mut T, status: u16, ctype: &[u8]) {
    await send(conn, status, ctype, true, "",
        "")
}

// The length of a chunk in hexadecimal and CR LF, at the front of out.
fn chunk_size(out: &mut [u8], n: usize) -> usize {
    var digits: usize = 1
    while digits < 8 && (n >> (digits * 4)) != 0 { digits += 1 }
    var i: usize = 0
    while i < digits {
        let d = ((n >> ((digits - 1 - i) * 4)) & 15) as u8
        out[i] = if d < 10 { 48 + d } else { 87 + d }
        i += 1
    }
    out[digits] = 13
    out[digits + 1] = 10
    digits + 2
}

// One chunk: its length, the data, CR LF. Empty data is no chunk at all
// (an empty chunk is the end).
pub async fn chunk<T: Stream>(conn: &mut T, data: &[u8]) {
    if data.len() == 0 { return }
    var h: [u8; 48] = [0; 48]
    var n = chunk_size(&mut h, data.len())
    if n + data.len() + 2 <= 48 {
        n = append(&mut h, n, data)
        n = append(&mut h, n, "\r\n")
        _ = await conn.write(&h[0..n])
    } else if (await conn.write(&h[0..n])).is_ok() && (await conn.write(data)).is_ok() {
        _ = await conn.write("\r\n")
    }
}

// A formatted chunk, at most FMT_MAX bytes.
#[format]
pub async fn chunk_fmt<T: Stream>(conn: &mut T, data: fmt.Text<128>) {
    await chunk(conn, data.bytes())
}

// The last chunk: the response is complete, and the connection free for
// the next request.
pub async fn end_chunked<T: Stream>(conn: &mut T) {
    _ = await conn.write("0\r\n\r\n")
}

// ---- the client ---------------------------------------------------------------

// A request line's method.
pub fn method_name(m: Method) -> &flash [u8] {
    match m {
        Method.Get => "GET",
        Method.Head => "HEAD",
        Method.Post => "POST",
        Method.Put => "PUT",
        Method.Delete => "DELETE",
        Method.Patch => "PATCH",
        Method.Options => "OPTIONS",
        Method.Other | Method.Invalid => "GET",
    }
}

// A request: the request line, Host, and with a body its Content-Type
// (none for an empty ctype) and Content-Length; a request without body
// and ctype has neither (a GET).
//
//     await http.request(&mut conn, Get, "example.org", "/temp", "", "")
pub async fn request<T: Stream>(conn: &mut T, method: Method, host: &[u8], path: &[u8],
    ctype: &[u8], body: &[u8]) {
    // the first line and Host go out on their own when they are long (a
    // path with a long query); what follows is short
    var h: [u8; HEAD_MAX] = [0; HEAD_MAX]
    var n: usize = 0
    match fmt.write(&mut h, "{} {} HTTP/1.1\r\nHost: {}\r\n", method_name(method), path, host) {
        Ok(k) => { n = k }
        Err(_) => {
            if (await conn.write(method_name(method))).is_err() { return }
            if (await conn.write(" ")).is_err() { return }
            if (await conn.write(path)).is_err() { return }
            if (await conn.write(" HTTP/1.1\r\nHost: ")).is_err() { return }
            if (await conn.write(host)).is_err() { return }
            n = append(&mut h, 0, "\r\n")
        }
    }
    let typed = ctype.len() > 0
    let rest = &mut h[n..HEAD_MAX]
    let made = if typed || body.len() > 0 {
        fmt.write(rest, "{}{}{}Content-Length: {}\r\n\r\n", if typed { "Content-Type: " } else { "" },
            ctype, if typed { "\r\n" } else { "" }, body.len())
    } else {
        fmt.write(rest, "\r\n")
    }
    match made {
        Ok(k) => { n += k }
        Err(_) => {
            // a content type the buffer does not hold: no request at all
            return
        }
    }
    if n + body.len() <= HEAD_MAX {
        n = append(&mut h, n, body)
        _ = await conn.write(&h[0..n])
    } else if (await conn.write(&h[0..n])).is_ok() {
        _ = await conn.write(body)
    }
}

// A request whose body is formatted, at most FMT_MAX bytes of it.
#[format]
pub async fn request_fmt<T: Stream>(conn: &mut T, method: Method, host: &[u8], path: &[u8],
    ctype: &[u8], body: fmt.Text<128>) {
    await request(conn, method, host, path, ctype, body.bytes())
}

// A response, as views over the buffer it was read into; status is 0
// when there is none, with the reason in error.
pub struct Response {
    pub status: u16,
    pub headers: Headers,
    pub body: &[u8],          // all of it, a chunked one decoded
    pub keep_alive: bool,     // the connection can take another request
    pub minor: u8,
    pub error: Error,
}

// A hexadecimal digit's value, or 16.
fn hex(c: u8) -> usize {
    if digit(c) {
        (c - 48) as usize
    } else if c >= 97 && c <= 102 {
        (c - 87) as usize
    } else if c >= 65 && c <= 70 {
        (c - 55) as usize
    } else {
        16
    }
}

// Where a chunked body is while it is decoded in place: b[body..w] is the
// data so far, b[r..have] the coded bytes not looked at yet.
struct Chunks {
    w: usize,
    r: usize,
    done: bool,
    error: Error,
}

// Decodes what is complete of b[c.r..have] (RFC 9112 §7.1): each chunk's
// data moves down to c.w. Stops at the last chunk's blank line (done), at
// a chunk that is not all there, or at an error. Returns have: the coded
// bytes left are moved down behind the data, so the buffer's free end
// takes the next read.
fn dechunk(b: &mut [u8], have: usize, c: &mut Chunks) -> usize {
    loop {
        // the chunk's first line: its size, an extension ignored
        let eol = find(&b[0..have], c.r, 10)
        if eol == have { break }
        var size: usize = 0
        var i = c.r
        while i < eol && hex(b[i]) < 16 {
            if size > CAP_MAX {
                c.error = Error.BodyTooLarge
                return have
            }
            size = size * 16 + hex(b[i])
            i += 1
        }
        if i == c.r || eol == 0 || b[eol - 1] != 13 || (i != eol - 1 && b[i] != 59) {
            c.error = Error.Syntax
            return have
        }
        if size == 0 {
            // the trailer section: lines up to the blank one
            var ls = eol + 1
            loop {
                let le = find(&b[0..have], ls, 10)
                if le == have { break }
                if le == ls + 1 && b[ls] == 13 {
                    c.done = true
                    c.r = le + 1
                    return have
                }
                ls = le + 1
            }
            break
        }
        if eol + 1 + size + 2 > have {
            // not all there; once the rest is moved down behind the data,
            // the chunk as coded must fit what is left of the buffer
            if c.w + (eol + 1 - c.r) + size + 2 > b.len() {
                c.error = Error.BodyTooLarge
                return have
            }
            break
        }
        if b[eol + 1 + size] != 13 || b[eol + 2 + size] != 10 {
            c.error = Error.Syntax
            return have
        }
        var k: usize = 0
        while k < size {
            b[c.w + k] = b[eol + 1 + k]
            k += 1
        }
        c.w += size
        c.r = eol + 1 + size + 2
    }
    // the coded rest behind the data
    var k: usize = 0
    while c.r + k < have {
        b[c.w + k] = b[c.r + k]
        k += 1
    }
    c.r = c.w
    c.w + k
}

// Reads a response from conn into buf: its head, and all of its body — by
// its Content-Length, decoded from chunks, or to the end of the stream.
// A 1xx response before it is skipped. The response of a HEAD request has
// no body whatever its head says: read_response would wait for one.
pub async fn read_response<T: Stream, N: usize>(conn: &mut T, buf: &mut [u8; ..N]) -> Response {
    while buf.push(0).is_some() {}
    var h = no_head(Error.HeadTooLarge)
    var have: usize = 0
    var at: usize = 0
    var end: usize = 0
    var body_end: usize = 0
    var to_close = false
    if N >= 16 && N <= CAP_MAX {
        let cap = N - STATE
        var scan: usize = 0
        h.error = Error.None
        loop {
            at = blank_lines(&buf[0..have])
            if scan < at { scan = at }
            var found: usize = 0
            match head_end(&buf[0..have], scan) {
                Ok(e) => { found = e }
                Err(e) => {
                    h.error = e
                    break
                }
            }
            if found > 0 {
                h = parse_head(&buf[0..found], at, found, true)
                match h.error {
                    Error.None => {}
                    _ => break,
                }
                if h.status >= 200 || h.status == 101 {
                    end = found
                    break
                }
                // an interim response: drop it, and look at what follows
                var k: usize = 0
                while found + k < have {
                    buf[k] = buf[found + k]
                    k += 1
                }
                have = k
                scan = 0
                continue
            }
            scan = if have > at + 3 { have - 3 } else { at }
            if have == cap {
                h.error = Error.HeadTooLarge
                break
            }
            match await conn.read(&mut buf[have..cap]) {
                Ok(0) => {
                    h.error = if have == at { Error.Closed } else { Error.Syntax }
                    break
                }
                Ok(n) => { have += n }
                Err(_) => {
                    h.error = Error.Closed
                    break
                }
            }
        }
        body_end = end
        let bodiless = h.status == 204 || h.status == 304 || h.status < 200
        if end > 0 && !bodiless && h.chunked {
            var c = Chunks { w: end, r: end, done: false, error: Error.None }
            loop {
                have = dechunk(&mut buf[0..cap], have, &mut c)
                match c.error {
                    Error.None => {}
                    _ => {
                        h.error = c.error
                        break
                    }
                }
                if c.done { break }
                if have == cap {
                    h.error = Error.BodyTooLarge
                    break
                }
                match await conn.read(&mut buf[have..cap]) {
                    Ok(0) => {
                        h.error = Error.Syntax
                        break
                    }
                    Ok(n) => { have += n }
                    Err(_) => {
                        h.error = Error.Closed
                        break
                    }
                }
            }
            body_end = c.w
        } else if end > 0 && !bodiless && h.has_length {
            body_end = end + h.length
            if body_end > cap { h.error = Error.BodyTooLarge }
            loop {
                match h.error {
                    Error.None => {}
                    _ => break,
                }
                if have >= body_end { break }
                match await conn.read(&mut buf[have..cap]) {
                    Ok(0) => { h.error = Error.Syntax }
                    Ok(n) => { have += n }
                    Err(_) => { h.error = Error.Closed }
                }
            }
        } else if end > 0 && !bodiless {
            // no length: the body is what comes until the peer closes
            to_close = true
            loop {
                if have == cap {
                    h.error = Error.BodyTooLarge
                    break
                }
                match await conn.read(&mut buf[have..cap]) {
                    Ok(0) => break,
                    Ok(n) => { have += n }
                    Err(_) => {
                        h.error = Error.Closed
                        break
                    }
                }
            }
            body_end = have
        }
    }
    match h.error {
        Error.None => {}
        _ => {
            h = no_head(h.error)
            end = 0
            body_end = 0
        }
    }
    Response {
        status: h.status,
        headers: Headers { lines: &buf[h.lines..h.lines_end] },
        body: &buf[end..body_end],
        keep_alive: h.status != 0 && !to_close && (if h.minor == 0 { h.keep && !h.close } else { !h.close }),
        minor: h.minor,
        error: h.error,
    }
}
