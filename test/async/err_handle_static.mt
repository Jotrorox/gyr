// mote: ir
// A handle is the index of a slot of the task one function spawned, which
// the pass traces in that function's own memory; a static that holds
// one cannot be.
async fn worker() -> u8 { 1 }

// error@+1: a handle in a static is not supported by the Phase 1 async lowering
static var LAST: Option<Handle<u8>> = None

async fn main() {
    let h = await spawn worker()
    // error@+1: a handle stored outside the function's own memory is not supported by the Phase 1 async lowering
    LAST = Some(h)
}
