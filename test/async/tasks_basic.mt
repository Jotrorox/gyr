// mote: size --tasks
// `mote size --tasks` prints each task's state, field by field
// (docs/async.md §2, §11). By hand, byte-aligned, fields that are never
// live at the same time sharing bytes:
//
//   step.state    0  tag u8                                  1 byte
//   worker.state  0  tag u8                                  1
//                 1  ret: u16, written only when worker
//                    completes, when n and total are dead:
//                    it shares bytes 1-2 with them           2
//                 1  n: u8 (a parameter, used after the
//                    await)                                  1
//                 2  total: u16 (live across the await)      2
//                 4  i: u8 (live across the await)           1
//                 5  fut0: step.state (awaited)              1
//                                        total (bytes 0-5)   6 bytes
//   main.state    0  tag u8                                  1
//                 1  h: u8 (a handle, held across `await h`) 1
//                    (the spawn's Result<Handle, Busy> is
//                    read before the await: not held)        0
//                                                    total   2 bytes
//   RAM: main 2 x 1 slot + worker 6 x 1 slot = 8 bytes, 2 of 8 slots.
//
// (n comes from a static: a constant argument would be folded into the
// body by pass_mconst, and then n is no field at all.)
static LIMIT: Atomic<u8> = Atomic.new(5)

async fn step() {}

async fn worker(n: u8) -> u16 {
    var total: u16 = 0
    var i: u8 = 0
    while i < n {
        await step()
        total +%= i as u16
        i += 1
    }
    total
}

async fn main() {
    if let Ok(h) = spawn worker(LIMIT.load()) {
        let t = await h
    }
}
