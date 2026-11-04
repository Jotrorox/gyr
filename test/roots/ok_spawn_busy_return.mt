// mote: check --roots
// Busy hands the spawn's arguments back with their roots: a reference to
// a static comes back as one, and may be returned or kept.
static N: u8 = 7
static var SLOT: ?&u8 = None

async fn worker(r: &u8) {}

async fn start(r: &u8) -> &u8 {
    match spawn worker(r) {
        Ok(h) => r,
        Err(b) => b.r,
    }
}

async fn main() {
    spawn worker(&N).or_else { SLOT = Some(it.r) }
    let k = await start(&N)
}
