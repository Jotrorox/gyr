// mote: size --tasks
// Futures that are live at the same point never share bytes
// (docs/async.md §2). By hand:
//
//   a.state, b.state   tag u8 (1) + ret: u8 (1)                   = 2 each
//   sel.state     tag (1) + fut0: a.state at 1 (2) + fut1: b.state
//                 at 3 (2): a select polls both arms at once, so
//                 both are live at its point                       = 5
//   early.state   tag (1) + fut0: a.state at 1 (2) + fut1: b.state
//                 at 3 (2): a's future is built before b is awaited
//                 and awaited after it, so it is live at both
//                 points                                           = 5
//   lend.state    tag (1) + buf: [u8; 4] at 1 (4): its address is an
//                 argument of fill's future, so it escapes and shares
//                 bytes with nothing, not even a's state, built after
//                 fill is done; fut0: fill.state at 5 (3); fut1: a.state
//                 (2) shares bytes with fut0 at 5, since fill's future
//                 is done before a's is built (that is the other side:
//                 two futures awaited one after the other)           = 8
//   fill.state    tag (1) + into: &mut [u8; 4] (2)                  = 3
//   RAM: main 1 + sel 5 + early 5 + lend 8 = 19 bytes, 4 of 8 slots.
static X: Atomic<bool> = Atomic.new(false)
static Y: Atomic<bool> = Atomic.new(false)

async fn a() -> u8 {
    await X.wait()
    1
}

async fn b() -> u8 {
    await Y.wait()
    2
}

async fn fill(into: &mut [u8; 4]) {
    await X.wait()
    into[0] = 7
}

async fn sel() -> never {
    loop {
        select {
            v = a() => {}
            w = b() => {}
        }
    }
}

async fn early() {
    let fa = a()
    let y = await b()
    let x = await fa
}

async fn lend() {
    var buf: [u8; 4] = [0; 4]
    await fill(&mut buf)
    let z = await a()
}

async fn main() {
    spawn sel()
    spawn early()
    spawn lend()
}
