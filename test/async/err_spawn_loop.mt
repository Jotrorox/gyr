// mote: ir
// A spawn site inside a loop needs a slot per live instance, which a
// function without #[pool(N)] does not have (docs/async.md §6); the
// error names the fix.
async fn worker() {}

async fn main() {
    var i: u8 = 0
    while i < 3 {
        // error@+1: the spawn of worker is inside a loop, so it needs more than one slot; add #[pool(N)] to async fn worker to reserve N slots
        spawn worker()
        i += 1
    }
}
