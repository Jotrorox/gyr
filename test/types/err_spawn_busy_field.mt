// mote: check
// Busy's fields are the spawned function's parameters.
affine struct Sock { fd: u8 }
fn accept() -> Sock { Sock { fd: 1 } }
fn close(s: Sock) {
    let Sock { fd } = s
}

async fn client(sock: Sock, id: u8) { sock.close() }
async fn main() {
    // error@+1: Busy<client> has no field 'conn'; its fields are the parameters of client: 'sock', 'id'
    spawn client(accept(), 1).or_else { close(it.conn) }
}
