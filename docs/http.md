# std.http — HTTP/1.1 over a stream: request views, response writers, a client

This file is the spec of Phase 3's task 63: the modules `std/http/http.gyr`
(`use std.http`), `std/stream/stream.gyr` (`use std.stream`, the transport
it is written against) and `std/test/pipe/pipe.gyr` (`use std.test.pipe`,
a stream in memory for tests), the corpus and scripts of `test/http/`,
and the three things the compiler learned for them: a constant that names
a variant as a pattern (§3, docs/ir.md §4), a `[T]` constant with the
length of its value (docs/comptime.md §4), and format calls (docs/fmt.md
§9). The code follows this file; when they disagree, the code is wrong
or this file is changed first, in the same commit.

doc.pdf: "http/ HTTP/1.1 request views, response writer, keep-alive;
server + client (2)"; the web server example (§5 below); "Streams need
nothing new … `while let Ok(req) = await http.read_request(…)` is the
HTTP keep-alive loop". The plan (task 63): "an HTTP/1.1 request reader
that parses into views over the task's buffer (method, path, query,
headers by name, content length), keep-alive, chunked responses for
bodies of unknown length, a response writer with status and content
type, and a client with the same shapes; no router, no middleware,
`match` on `(method, path)` is the router."

The grammar is RFC 9112's (HTTP/1.1), with RFC 9110's tokens. Section
numbers below are RFC 9112's unless they say otherwise.

## 1. A server

```
use exec.full.with_timeout
use std.http
use std.http.{Get, Invalid}

#[pool(64)]
async fn serve(var conn: net.TcpStream) {
    var buf: [u8; ..1024] = []
    while let Ok(req) = await with_timeout(10.s(), http.read_request(&mut conn, &mut buf)) {
        match (req.method, req.path) {
            (Get, "/")     => await http.respond(&mut conn, 200, "text/html", PAGE),
            (Get, "/temp") => await http.respond_fmt(&mut conn, 200, "application/json",
                                  "{{\"seq\": {}, \"c\": {}}}", latest.get().seq, latest.get().temp),
            (Invalid, _)   => await http.refuse(&mut conn, req.error),
            _              => await http.respond(&mut conn, 404, "text/plain", "not found"),
        }
        if !req.keep_alive { break }
    }
    conn.close()
}
```

This is doc.pdf's example with two additions, each a line: `use
std.http.{Get, Invalid}` (§3: the methods are constants of the module,
which a program imports to write them bare), and the `(Invalid, _)` arm
(§4: what was no request is answered by its error, not by a 404). Without
that arm the example works as doc.pdf prints it; a malformed request then
gets the `_` arm's 404 and the loop still ends, since `keep_alive` is
false.

## 2. The stream: `std.stream`

```
pub enum Error { Reset, Timeout }

pub trait Stream {
    async fn read(&mut self, buf: &mut [u8]) -> Result<usize, Error>
    async fn write(&mut self, data: &[u8]) -> Result<(), Error>
    fn close(self)
}
```

- `read` puts at most `buf.len()` bytes at the front of `buf` and waits
  until there is at least one: `Ok(n)`, n > 0. `Ok(0)` means the peer
  closed its side and everything it sent was read.
- `write` writes all of `data`, waiting for room as often as it takes.
- `close` ends the stream; for an affine stream it is the closer the
  cancel glue calls (docs/async.md §7), which is how a connection whose
  task is cancelled by `with_timeout` is closed.
- `Error.Reset`: the peer reset the connection or the link is gone;
  `Error.Timeout`: the transport gave up (a retransmission limit). After
  either the stream is of no use.

Dispatch is static (docs/bytes.md §6.1): a type implements the trait by
having `read`, `write` and `close` in its own module with itself as the
first parameter. `std.net`'s `TcpStream` (task 62) becomes one by those
three functions (its `write` writes all of the data since task 64; its
partial copy, which cut every response longer than the send ring, is
`write_some`, docs/net.md §9; `test/http/gate/` is the case); `std.test.pipe.Pipe` is one; a host's socket will be.
The trait lives in a module of its own, below both `std.http` and
`std.net`, so that neither needs the other. (doc.pdf's tree has `io/`
with Read and Write traits at Tier 1; `io` is the comptime interpreter's
name for file reading, docs/comptime.md §4, so the module is `stream`.)

## 3. Requests

```
pub enum Method { Get, Head, Post, Put, Delete, Patch, Options, Other, Invalid }
pub const Get: Method = Method.Get      // … one constant per variant

pub struct Request {
    pub method: Method,
    pub path: &[u8],
    pub query: &[u8],
    pub headers: Headers,
    pub body: &[u8],
    pub content_length: usize,
    pub keep_alive: bool,
    pub minor: u8,
    pub error: Error,
}

pub async fn read_request<T: Stream, N: usize>(conn: &mut T, buf: &mut [u8; ..N]) -> Request
```

`read_request` reads the next request from `conn` into `buf` and gives
it as **views over `buf`**: `path`, `query`, the header lines and `body`
are slices of the buffer; nothing is copied or allocated, and the
Request borrows the buffer until the next call (the root checker holds a
program to it).

- `method`: `Other` for a method the enum does not name (`PROPFIND`);
  methods are case-sensitive, so `get` is `Other`. **A constant that
  names a variant without payload is a pattern** (`src/ir_lower.c`,
  `pat`): `(Get, "/")` tests the tag as `(Method.Get, "/")` does, and a
  string pattern compares a slice's bytes, so `match` on `(req.method,
  req.path)` is the router.
- `path` and `query`: the target split at its first `?`, **as sent**:
  nothing is percent-decoded (a view cannot be), so `/a%20b` stays that.
  `query` is empty without a `?`. For a target in absolute form
  (`http://host:80/temp?x`, §3.2.2) the path is what follows the
  authority, empty when nothing does; for `OPTIONS *` it is `*`.
- `headers`: §3.1.
- `body`: `content_length` bytes, all in the buffer. A request's body
  comes with its `Content-Length`; a chunked request is refused (§4).
- `keep_alive`: whether the connection stays open after the response
  (§9.3): HTTP/1.1 unless `Connection` lists `close`; HTTP/1.0 only when
  it lists `keep-alive`. A server ends its loop when it is false.
- `minor`: 0 for HTTP/1.0, else 1 (a later 1.x is 1.1's syntax, §2.3).
- `error`: `Error.None` for a request; else `method` is `Invalid` (§4).

Empty lines before a request are skipped (§2.2). Lines end in CR LF; a
bare LF or a bare CR is an error.

### 3.1 Headers

```
pub struct Headers { … }                // req.headers, resp.headers
pub struct Field { pub name: &[u8], pub value: &[u8], pub next: usize }

pub fn get(h: &Headers, name: &flash [u8]) -> Option<&[u8]>
pub fn at(h: &Headers, pos: usize) -> Option<Field>
```

`req.headers.get("content-type")` is the value of the first line of that
name, compared without regard to case; the name is given in lower case,
as a string. A value is the line's text after the colon without the
blanks around it (§5: OWS). `at(pos)` walks the lines in the order sent:
`at(0)` is the first, and a Field's `next` is the position of the one
after it:

```
var pos: usize = 0
while let Some(f) = req.headers.at(pos) { …; pos = f.next }
```

A header line is checked when the request is read (§5): the name a token
right before the colon (no blank between them), the value without
control characters other than a tab, no folded lines.

### 3.2 The buffer is the reader's

`buf` starts empty (`[u8; ..N] = []`). From the first call on it is the
reader's: `read_request` fills the array to its capacity, so its length
is N, and keeps its own state in the last `http.STATE` = 4 bytes — how
long the last request was and how many bytes were read, two `u16`. So

- a request, head and body together, may be `N − 4` bytes;
- N is at least 16 and at most 65 535; another size refuses every
  request (`Error.HeadTooLarge`);
- **bytes read beyond a request are the next request's**: a client may
  send two requests in one segment, and the second call moves what was
  left to the front and goes on from there, reading from the stream only
  when it needs more (test `requests_behind_each_other`: three requests,
  two reads).

The state is written when a request is complete, so a read cancelled by
`with_timeout` leaves the buffer as the last request left it.

## 4. What is no request

`read_request` always gives a Request. When there is none, `method` is
`Invalid`, the views are empty, `keep_alive` is false, and `error` says
why:

| `error` | when | `refuse` answers |
|---|---|---|
| `Closed` | the peer closed, or the stream failed, before a request's first byte | nothing |
| `Syntax` | not a request as RFC 9112 writes one (below), or the stream ended inside one | 400 |
| `HeadTooLarge` | the buffer is full and the head's blank line has not come | 431 |
| `UriTooLong` | the same, and not even the request line's end has | 414 |
| `BodyTooLarge` | head and `Content-Length` together are more than `N − 4` | 413 |
| `Version` | `HTTP/` and a version that is not 1.x (the HTTP/2 preface) | 505 |
| `Encoding` | a request with `Transfer-Encoding` | 501 |

`Syntax` is: a line that does not end in CR LF; a request line that is
not `method SP target SP HTTP/d.d` with a token for the method and a
target of visible characters that starts with `/`, is `*`, or is in
absolute form; a header line without a colon, with a name that is no
token (a blank before the colon), with a control character in its value,
or folded (§5.2); `Content-Length` that is not digits, or two that
differ (§6.3); `Content-Length` together with `Transfer-Encoding` (§6.3:
request smuggling); an HTTP/1.1 request without `Host`, or any request
with two (§3.2).

`http.refuse(&mut conn, req.error)` writes the status of the table as a
`text/plain` response with `Connection: close`, and nothing for `Closed`
and `None`. The reader itself never writes: there is no hidden response.
After an error the stream's bytes have no framing any more; the buffer's
state is reset, and the server closes.

## 5. Keep-alive and its timeout

`while let Ok(req) = await with_timeout(10.s(), http.read_request(&mut
conn, &mut buf)) { … if !req.keep_alive { break } }` is the keep-alive
loop (doc.pdf). `with_timeout` (docs/exec.md §14.8) is the timeout's
hook: `read_request` waits only in the stream's `read`, so a client that
keeps the connection and sends nothing is given up by cancelling the
read where it waits; the loop ends with `Err(Timeout.Elapsed)`, and
`conn.close()` follows. That is why `read_request` gives a Request and
not a Result: the `Ok` of the loop is `with_timeout`'s. The loop also
ends by `keep_alive` (the client asked for `Connection: close`, or sent
HTTP/1.0) and by `Invalid` (the peer closed: `keep_alive` is false).

A server answers every request in the order read; requests that came
behind each other (§3.2) wait in the buffer.

## 6. Responses

```
pub async fn respond<T: Stream>(conn: &mut T, status: u16, ctype: &[u8], body: &[u8])
pub async fn respond_with<T: Stream>(conn: &mut T, status: u16, ctype: &[u8], lines: &[u8], body: &[u8])
#[format] pub async fn respond_fmt<T: Stream>(conn: &mut T, status: u16, ctype: &[u8], "…", args…)
pub async fn refuse<T: Stream>(conn: &mut T, e: Error)
pub async fn begin_chunked<T: Stream>(conn: &mut T, status: u16, ctype: &[u8])
pub async fn chunk<T: Stream>(conn: &mut T, data: &[u8])
#[format] pub async fn chunk_fmt<T: Stream>(conn: &mut T, "…", args…)
pub async fn end_chunked<T: Stream>(conn: &mut T)
pub fn reason(status: u16) -> &flash [u8]
```

`respond(&mut conn, 200, "text/html", PAGE)` writes

```
HTTP/1.1 200 OK\r\n
Content-Type: text/html\r\n
Content-Length: 9\r\n
\r\n
<p>hi</p>
```

- The status line's reason is `reason(status)`: the phrase of the
  nineteen codes a small server sends (200, 201, 204, 301, 302, 304, 400,
  401, 403, 404, 405, 408, 413, 414, 431, 500, 501, 503, 505), empty for
  any other (§4: a client ignores it).
- `Content-Type` is left out for an empty `ctype`.
- `respond_with` puts header lines of the caller's between
  `Content-Length` and the blank line: whole lines, each with its CR LF
  (`"Location: /\r\n"`).
- `respond_fmt` formats the body (docs/fmt.md §9): the format string and
  its arguments stand where the function declares a `fmt.Text<128>`, so
  the body is at most `http.FMT_MAX` = 128 bytes and is cut there. A
  longer one is formatted by the program into a buffer of its own
  (`fmt.write`) and sent by `respond`.
- **One write when it fits.** The head is made in a buffer of
  `http.HEAD_MAX` = 128 bytes, in the task's state while the write
  waits; a body that fits behind it goes out with it in one `write` (one
  segment: the JSON of §1 is 97 bytes), a longer one in a second write,
  from where it lies (no copy: a page in flash stays in flash). A head
  that does not fit the buffer — a very long content type, or lines of
  `respond_with` — is not sent cut: the response is `500 Internal Server
  Error` with `Connection: close`.
- A write that fails is not reported: the functions return `()`, as
  doc.pdf's example uses them, and the next `read_request` finds the
  stream closed.
- Nothing says `Connection: keep-alive`: HTTP/1.1 is persistent by
  default (§9.3), and a server that ends its loop closes the stream,
  which every response's `Content-Length` allows.
- A response to `HEAD` is the program's to make: `respond(…, "")` gives
  `Content-Length: 0`.

**Chunked** (§7.1), for a body whose length is not known when the
response starts, HTTP/1.1 only: `begin_chunked` writes the head with
`Transfer-Encoding: chunked`; each `chunk` its length in hexadecimal, CR
LF, the data, CR LF (one write up to 42 bytes of data, three above);
`chunk` of nothing writes nothing, since a chunk of length zero is the
end; `end_chunked` writes that end, `0\r\n\r\n`, after which the
connection takes the next request. `chunk_fmt` formats a chunk of at
most `FMT_MAX` bytes.

## 7. The client

```
pub async fn request<T: Stream>(conn: &mut T, method: Method, host: &[u8], path: &[u8], ctype: &[u8], body: &[u8])
#[format] pub async fn request_fmt<T: Stream>(conn: &mut T, method: Method, host: &[u8], path: &[u8], ctype: &[u8], "…", args…)
pub async fn read_response<T: Stream, N: usize>(conn: &mut T, buf: &mut [u8; ..N]) -> Response

pub struct Response {
    pub status: u16,
    pub headers: Headers,
    pub body: &[u8],
    pub keep_alive: bool,
    pub minor: u8,
    pub error: Error,
}
```

The same shapes turned round. `request(&mut conn, Get, "example.org",
"/temp", "", "")` writes the request line, `Host`, and — with a body or
a content type — `Content-Type` and `Content-Length`, then the body, in
one write when it all fits `HEAD_MAX`; a request line and `Host` longer
than that go out in five writes of their own. `Other` and `Invalid` are
sent as `GET`. `request_fmt` formats the body.

`read_response` reads a response into `buf` as views: `status`, the
header lines (§3.1's `get` and `at`) and **all of the body**, which must
fit the buffer (`N − 4`, as a request):

- by `Content-Length`;
- **decoded from chunks** when `Transfer-Encoding` is `chunked` (§7.1),
  in place: each chunk's data moves down over its size line, so `body`
  is the data joined; chunk extensions and the trailer section are read
  and dropped;
- up to the peer's close when the response has neither (§6.3), and then
  `keep_alive` is false.

A 1xx response before it is skipped (RFC 9110 §15.2); 204 and 304 have no
body. `status` is 0 when there is no response, with the reason in `error`
(§4's values: `Closed`, `Syntax`, `HeadTooLarge`, `BodyTooLarge`,
`Version`, `Encoding` for a transfer coding other than `chunked`). Not
there: the response to a `HEAD` request (its head names a length and no
body follows: `read_response` would wait for one), and bytes behind a
response (they are dropped; a client sends its next request after the
response).

### 7.1 What it costs

Every function generic in the stream is an instance per stream type, and
`read_request` and `read_response` also per buffer size; a program uses
one of each, and sets `[build] mono_budget` (docs/passes.md §3) above the
default 256, since an instance is more than that (`std/http/tests/
gyr.toml`: 2048). The parsing is plain functions over slices, once.

Measured on the RP2040 (`test/http/keepalive`, the server of §1 over a
pipe; `test/http/run.sh` holds the whole image, the executor and the pipe
included, to 16 KB): 13 451 bytes of flash, of which about 9.5 KB are
`std.http` and the formatter (`serve.poll`, with `read_request` and the
parser copied into it, is 7.9 KB). The task's state is the buffer and
574 bytes: 200 for the reader, 160 for a response's head and its write,
and twice the 136 of a `Text<128>` while `respond_fmt` waits (the
caller's and the callee's). A program that only uses the server pays for
none of the client: `read_response`, the chunk decoder and `request`
are functions of their own.

## 8. Tests

### 8.1 `std.test.pipe`: a stream in memory

```
var conn: pipe.Pipe<160> = pipe.new("GET / HTTP/1.1\r\nHost: x\r\n\r\n", chunk = 7)
```

A `Pipe<n>` is a `Stream` whose peer sends `input` — a slice in flash: a
string, or a file read at comptime — at most `chunk` bytes a read (0: all
that is left), and then closes; what is written to it is kept, its first
`n` bytes, for `conn.output()`.

| item | what |
|---|---|
| `new<n>(input: &flash [u8], chunk: usize = 0) -> Pipe<n>` | the pipe |
| `ends(p, End.Closed \| End.Reset \| End.Stall)` | what a read finds after the input: `Ok(0)`, `Err(Error.Reset)`, or nothing ever (the read waits on a flag nothing sets, until its task is cancelled: §5's timeout) |
| `feed(p, input)` | more input, as if sent later |
| `output(p) -> &[u8]`, `clear(p)` | what was written; forget it |
| `p.sent`, `p.writes`, `p.reads`, `p.closed` | bytes written, calls of `write` and `read`, whether `close` was called |

A pipe is not affine, so that a test can look at it after `close`.

### 8.2 The corpus

`test/http/corpus/*.http` are 40 raw requests, each the bytes a client
sent (CR LF line ends; `corpus/.gitattributes` keeps git from touching
them): 22 that RFC 9112 accepts — browsers', curl's, every method, a
body, HTTP/1.0 with and without keep-alive, `Connection` lists, the
absolute form, empty lines in front, header names in odd case with blank
and empty values, two requests behind each other, percent-encoding and
obs-text — and 18 it does not — bare LF, no `Host`, two, a blank before
the colon, a folded line, no version, the HTTP/2 preface, a TLS
ClientHello, a chunked request, `Transfer-Encoding` with
`Content-Length`, two lengths, a length that is no number, a head and a
body cut short, a NUL, a blank in the target, a head and a body too
large for the buffer.

**How the bytes get into the simulated program**: `test/http/corpus.gyr`
reads every file into flash at compile time, `const F01: [u8] = comptime
io.read_bytes("corpus/01_get_root.http")` (docs/comptime.md §4; the
files' hashes are in `test/http/gyr.lock`), and hands each to
`read_request` through a pipe with a 512-byte buffer, until the reader
says there is no further request. It prints a block per file on UART0 —
each request's method, path, query, version and keep-alive, its header
lines and its body, bytes outside printable ASCII as `%XX`; or `refused
STATUS`; or `closed` — then reads the same file again **a byte a read
and seven bytes a read**, and says whether the three readings gave the
same text.

`test/http/run.sh GYR ROOT [PART]` runs it in the simulator (the RP2040,
or the RP2350), takes the text from the report's `uart` line and compares
it with `test/http/corpus.txt`, which is written by hand from RFC 9112,
not from the reader's output. It also checks that every file is read and
has a block, that there are 40, that all 40 are the same in the three
chunkings, and the size of §7.1.

### 8.3 The rest

| case | what |
|---|---|
| `std/http/tests/request.gyr` | a GET with its views; header names and values; a POST read a byte at a time; keep-alive by version and `Connection`; three requests behind each other in two reads; empty lines; the absolute form and `*`; every error of §4 by its status; the buffer's limit to the byte; a reset stream |
| `std/http/tests/response.gyr` | each writer's bytes against RFC 9112, written by hand, and its number of writes: `respond`, doc.pdf's `respond_fmt` JSON (`{"seq": 1234, "c": 21.500}`) and a negative temperature, a body in a second write, `respond_with`, a status without a reason, a head that does not fit (the 500), `refuse`, a chunked response with `chunk_fmt` and a long chunk, writes to a reset stream |
| `std/http/tests/client.gyr` | `request` (GET, POST with and without a type), `request_fmt`, a request longer than the head's buffer; `read_response` by length, chunked in three chunkings and in a buffer the coded body does not fit, up to the close, behind a 100, 204 and 304, and each error |
| `test/http/keepalive/` | §1's loop as written, on the full executor: two requests then silence (answered; ended by the 10 s timeout with the core asleep), `Connection: close`, the peer's close; the bytes of each connection in the log, the task's state by `gyr size --tasks` |
| `test/ir/const_variant.gyr` | a constant that names a variant, as a pattern |
| `test/comptime/embed/` | a `[u8]` constant from `io.read_bytes`, in the IR |

The tests of `std/http/tests` run under `gyr test` on the RP2040 (their
`gyr.toml`), and in the suite on the RP2350 too.

## 9. Limits and what is not there

`STATE` (4 bytes of the buffer), `HEAD_MAX` (128: a response's head, a
request's first lines), `FMT_MAX` (128: a formatted body or chunk), a
buffer of 16 to 65 535 bytes. No router, no middleware, no percent- or
form-decoding, no cookies, no `Expect: 100-continue` (a client that waits
for it sends its body after a second), no request body in chunks, no
body larger than the buffer in either direction (a server streams a long
response with `begin_chunked`; a long request is refused with 413), no
`HEAD` in the client, no TLS of its own (doc.pdf: "the Tier 2 HTTP server
is plain HTTP by default"): HTTPS is std.tls's `Conn`, a stream like any
other, under the same reader and writers (docs/tls.md §10).

`std.http` is Tier 2 by doc.pdf's table. Nothing in it names a part or an
instruction set; its tests run on the RP2040 and the RP2350, and it has
not been built for an AVR part.
