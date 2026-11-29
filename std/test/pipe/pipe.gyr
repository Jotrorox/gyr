// std.test.pipe: a stream in memory, for tests of code written against
// std.stream.Stream (docs/http.md §8). What the peer sends is a byte
// slice in flash (a string, a file read at comptime); what the code under test writes is kept, as far
// as it fits n bytes, for the test to compare.
//
//     var conn: pipe.Pipe<128> = pipe.new("GET / HTTP/1.1\r\nHost: x\r\n\r\n", chunk = 7)
//     let req = http.read_request(&mut conn, &mut buf).block()
//     ...
//     assert(str.eq(conn.output(), "HTTP/1.1 200 OK\r\n..."))
use std.stream.Error

// What a read finds once every input byte was read.
pub enum End {
    Closed,    // the peer closed: Ok(0)
    Reset,     // Err(Error.Reset)
    Stall,     // nothing, ever: the read waits until its task is cancelled
}

pub struct Pipe<n: usize> {
    input: &flash [u8],
    pos: usize,
    chunk: usize,
    end: End,
    pub sent: usize,      // bytes written to it (the first n of them are kept)
    pub writes: usize,    // calls of write
    pub reads: usize,     // calls of read
    pub closed: bool,     // close() was called
    out: [u8; n],         // last: the fields before it stay at small offsets
}

// A flag nothing sets: what a stalled read waits on.
static NEVER: Atomic<bool> = Atomic.new(false)

// A pipe whose peer sends input, at most `chunk` bytes a read (0: all
// that is left at once), and then closes.
pub fn new<n: usize>(input: &flash [u8], chunk: usize = 0) -> Pipe<n> {
    Pipe {
        input: input,
        pos: 0,
        chunk: chunk,
        end: End.Closed,
        sent: 0,
        writes: 0,
        reads: 0,
        closed: false,
        out: [0; n],
    }
}

// What happens after the input: End.Closed unless this says otherwise.
pub fn ends<n: usize>(p: &mut Pipe<n>, end: End) { p.end = end }

// More input, as if the peer had sent it later: the bytes not read yet
// are dropped, and what was written so far is kept.
pub fn feed<n: usize>(p: &mut Pipe<n>, input: &flash [u8]) {
    p.input = input
    p.pos = 0
}

// Only the methods are instances of n; the work is done on slices, once
// (as std.test's MockI2c does).
pub async fn read<n: usize>(p: &mut Pipe<n>, buf: &mut [u8]) -> Result<usize, Error> {
    p.reads += 1
    if p.pos == p.input.len() {
        match p.end {
            End.Closed => return Ok(0),
            End.Reset => return Err(Error.Reset),
            End.Stall => {
                loop { await NEVER.wait() }
            }
        }
    }
    let k = take(p.input, p.pos, p.chunk, buf)
    p.pos += k
    Ok(k)
}

pub async fn write<n: usize>(p: &mut Pipe<n>, data: &[u8]) -> Result<(), Error> {
    p.writes += 1
    put(&mut p.out, p.sent, data)
    p.sent += data.len()
    Ok(())
}

// Copies input[pos..] to the front of buf: at most chunk bytes (0: no
// limit), at most buf's length. Returns how many.
fn take(input: &flash [u8], pos: usize, chunk: usize, buf: &mut [u8]) -> usize {
    var k: usize = 0
    while k < buf.len() && pos + k < input.len() && (chunk == 0 || k < chunk) {
        buf[k] = input[pos + k]
        k += 1
    }
    k
}

// Copies data to out[at..], as far as it fits.
fn put(out: &mut [u8], at: usize, data: &[u8]) {
    var i: usize = 0
    while i < data.len() && at + i < out.len() {
        out[at + i] = data[i]
        i += 1
    }
}

// A pipe is not affine, so that a test can look at it afterwards: close
// only notes that it was called.
pub fn close<n: usize>(p: &mut Pipe<n>) { p.closed = true }

// What was written to the pipe (its first n bytes).
pub fn output<n: usize>(p: &Pipe<n>) -> &[u8] {
    &p.out[0..(if p.sent < n { p.sent } else { n })]
}

// Forgets what was written, for the next exchange.
pub fn clear<n: usize>(p: &mut Pipe<n>) { p.sent = 0 }
