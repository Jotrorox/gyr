// mote: ir --after async --verify
// A handle may pass through the function's own memory (docs/async.md §6):
// or_else gives the Option<Handle> of a spawn, which the function stores
// in a slot and loads back. The pass follows it through the slots to its
// task, and makes every Handle<T> in a type the slot index, u8: the
// Option<Handle<u8>> an Option<u8> of the same bytes, as the
// Result<Handle<u8>, Busy<worker>> is a Result<u8, Busy<worker>>.
static GO: Atomic<bool> = Atomic.new(false)

async fn worker() -> u8 {
    await GO.wait()
    7
}

async fn main() {
    let w = spawn worker().or_else {}
    if let Some(h) = w {
        let v = await h
    }
}
