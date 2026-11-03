// mote: check
// await spawn waits for a free slot and gives the handle.
async fn worker() -> u8 { 1 }
async fn main() {
    let h = await spawn worker()
    h.cancel()
}
