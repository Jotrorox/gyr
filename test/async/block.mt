// mote: ir --after async --verify
// .block() outside async code (docs/async.md §10): the future's state is
// a slot of the caller's frame, built in place, and polled in a loop until
// it is ready; then its result is read. On a flag it spins on the flag
// and clears it. Library mode: every function is an entry point.
static READY: Atomic<bool> = Atomic.new(false)
static DATA: Atomic<u8> = Atomic.new(0)

struct Pair { a: u8, b: u8 }

async fn get(k: u8) -> u8 {
    await READY.wait()
    DATA.load() +% k
}

async fn pair() -> Pair {
    let a = await get(1)
    Pair { a: a, b: 2 }
}

fn sync_get(k: u8) -> u8 { get(k).block() }

fn sync_pair() -> u8 {
    let p = pair().block()
    p.a
}

fn sync_wait() { READY.wait().block() }
