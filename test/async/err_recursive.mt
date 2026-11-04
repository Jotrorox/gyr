// mote: ir
// An awaited call is nested in the caller's state, so an async fn that
// awaits itself would need an infinite state.
async fn down(n: u8) -> u8 {
    if n == 0 { return 0 }
    // error@+1: async fn down awaits itself; a recursive async fn has no finite state
    await down(n - 1)
}

async fn main() {
    let x = await down(3)
}
