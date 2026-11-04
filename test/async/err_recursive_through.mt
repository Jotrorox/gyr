// mote: ir
// Awaiting through another function closes the cycle too.
async fn ping(n: u8) {
    if n > 0 { await pong(n - 1) }
}

async fn pong(n: u8) {
    // error@+1: async fn ping awaits itself (through pong); a recursive async fn has no finite state
    await ping(n)
}

async fn main() { await ping(3) }
