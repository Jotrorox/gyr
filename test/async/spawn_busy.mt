// mote: ir --after async --verify
// A plain spawn (docs/async.md §6) never traps: it looks for a free slot
// of its task, lowest first. With one, it builds the state there and
// writes Ok(the slot index) into its Result; with none, it writes
// Err(Busy) and moves the arguments into the Busy, field by field, instead
// of into a state: sock (an affine struct, passed byval) with a memcpy, id
// (a scalar) with a store. main then closes the socket itself, as the
// concept's server does: `spawn client(sock).or_else { it.sock.close() }`,
// pool full: refuse, do not block.
affine struct Sock { fd: u8 }

fn accept() -> Sock { Sock { fd: 1 } }

fn close(s: Sock) {
    let Sock { fd } = s
}

static GO: Atomic<bool> = Atomic.new(false)
static ID: Atomic<u8> = Atomic.new(3)

#[pool(2)]
async fn client(sock: Sock, id: u8) {
    await GO.wait()
    COUNT.add(id)
    sock.close()
}

static COUNT: Atomic<u8> = Atomic.new(0)

async fn main() {
    loop {
        await GO.wait()
        let sock = accept()
        spawn client(sock, ID.load()).or_else { it.sock.close() }
    }
}
