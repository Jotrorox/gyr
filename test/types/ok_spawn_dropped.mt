// mote: check
// A spawn whose Result holds nothing affine may be dropped anywhere, in
// any async fn and in a loop (docs/async.md §6): only an affine argument
// makes the Busy something to handle.
#[pool(3)]
async fn tick(n: u8) {}

async fn start() {
    spawn tick(1)
}
async fn main() {
    await start()
    var i: u8 = 0
    while i < 2 {
        spawn tick(i)
        i += 1
    }
}
