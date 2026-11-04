// mote: size --tasks
// A debounced button: it awaits edge(), then after(), one after the
// other, so their nested states are never live at the same point and
// share bytes, the concept's "state enum" (docs/async.md §2). By hand:
//
//   edge.state    tag u8 (1) + ret: u8 (1)                       = 2
//   after.state   tag u8 (1) + left: u16 (2, live across its
//                 await; the parameter ticks is the constant 20,
//                 folded into the body, so it is no field)       = 3
//   button.state  offset 0  tag u8 (1)
//                 offset 1  level: u8 (1), held across `await after`
//                 offset 1  fut0: edge.state (2): live only at the
//                           first await, where level is not; it
//                           shares bytes 1-2 with level and fut1
//                 offset 2  fut1: after.state (3): live at the second
//                           await together with level, so it starts
//                           after level's byte 1, at 2 (first fit),
//                           and ends at 4                          = 5
//   Side by side it would be 1 + 1 + 2 + 3 = 7 bytes.
//   RAM: main 1 + button 5 = 6 bytes, 2 of 8 slots.
static EDGE: Atomic<bool> = Atomic.new(false)
static TICK: Atomic<bool> = Atomic.new(false)
static LEVEL: Atomic<u8> = Atomic.new(1)
static PRESSES: Atomic<u8> = Atomic.new(0)

async fn edge() -> u8 {
    await EDGE.wait()
    LEVEL.load()
}

async fn after(ticks: u16) {
    var left = ticks
    while left > 0 {
        await TICK.wait()
        left -= 1
    }
}

async fn button() -> never {
    loop {
        let level = await edge()
        await after(20)
        if level == 0 { PRESSES.add(1) }
    }
}

async fn main() { spawn button() }
