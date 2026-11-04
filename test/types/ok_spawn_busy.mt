// mote: check
// spawn returns Result<Handle, Busy>; Busy hands the arguments back by
// parameter name, so an affine socket can be closed.
affine struct Sock { fd: u8 }
fn accept() -> Sock { Sock { fd: 1 } }
fn close(s: Sock) {
    let Sock { fd } = s
}
fn peek(s: &Sock) -> u8 { s.fd }

async fn client(sock: Sock, id: u8) { sock.close() }
async fn worker() -> u8 { 7 }
async fn blink() {}

async fn main() {
    // pool full: refuse, do not block
    spawn client(accept(), 1).or_else { it.sock.close() }
    // a named parameter instead of it; a plain field is only read
    spawn client(accept(), 2).or_else { b =>
        let n: u8 = b.id +% peek(&b.sock)
        close(b.sock)
    }
    match spawn client(accept(), 3) {
        Ok(h) => h.cancel(),
        Err(b) => b.sock.close(),
    }
    match spawn worker() {
        Ok(h) => {
            let v: u8 = await h
        }
        Err(b) => {}
    }
    let busy: bool = spawn worker().is_err()
    // await spawn waits for a slot, so it gives the Handle itself
    let w: Handle<u8> = await spawn worker()
    let r: u8 = await w
    // nothing affine inside: the Result may be dropped
    spawn blink()
}
