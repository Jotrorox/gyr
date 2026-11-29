// std.stream: the byte stream std.http is written against (docs/http.md
// §2). A connection is anything with these three methods: std.net's
// TcpStream is one, std.test.pipe's Pipe another, a host's socket a third.
// Dispatch is static (docs/bytes.md §6.1): a type implements the trait by
// having read, write and close in its module, its own type first.
//
//     use std.stream.Stream
//     async fn serve<T: Stream>(conn: &mut T) { ... }

// Why a read or a write failed. After an error the stream is of no more
// use: close it.
pub enum Error {
    Reset,      // the peer reset the connection, or the link under it is gone
    Timeout,    // the transport gave up waiting for the peer (a retransmission limit)
}

pub trait Stream {
    // Reads at most buf.len() bytes into the front of buf, waiting until
    // there is at least one: Ok(n) with n > 0, or Ok(0) once the peer has
    // closed its side and every byte it sent was read.
    async fn read(&mut self, buf: &mut [u8]) -> Result<usize, Error>

    // Writes all of data, waiting for room as often as it takes.
    async fn write(&mut self, data: &[u8]) -> Result<(), Error>

    // Closes the stream for good. It is the closer of an affine stream
    // (docs/async.md §7): what a cancelled task's glue calls.
    fn close(self)
}
