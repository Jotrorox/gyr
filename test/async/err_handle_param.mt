// mote: ir
// A handle is the index of a slot of one task; one that comes in as a
// parameter cannot be traced to its task in Phase 1.
async fn worker() -> u8 { 1 }

// error@+1: a future or a handle as a parameter is not supported by the Phase 1 async lowering
async fn join(h: Handle<u8>) -> u8 { await h }

async fn main() {
    // error@+1: a future or a handle used as a value (passed, stored or returned) is not supported by the Phase 1 async lowering
    let x = await join(await spawn worker())
}
