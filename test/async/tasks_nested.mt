// mote: size --tasks
// An awaited async call is a nested state, not a task: the chain
// console -> read_line -> read_byte is one struct with one tag byte per
// level (docs/async.md §2), and main's select keeps both arms' futures.
// By hand (offsets in brackets):
//
//   read_byte.state  tag u8 [0] + ret: u8 [1]                       =  2
//   read_line.state  tag u8 [0]; ret: u8 [1], written when it
//                    completes, shares byte 1 with buf: &mut
//                    [u8; ..16] [1-2] (a parameter, dead by then);
//                    fut0: read_byte.state [3-4], live at the await
//                    with buf                                        =  5
//   console.state    tag u8 [0]
//                    + line: [u8; ..16] [1-17] (length byte + 16; its
//                      address is an argument of read_line's future,
//                      so it shares bytes with nothing)
//                    + fut0: read_line.state [18-22]                 = 23
//   button.state     tag u8                                          =  1
//   main.state       tag u8 (1) + fut0: button.state (1); the other
//                    arm waits on a static's flag, which needs no field =  2
//   RAM: main 2 + console 23 = 25 bytes, 2 of 8 slots.
static RX_READY: Atomic<bool> = Atomic.new(false)
static RX: Atomic<u8> = Atomic.new(0)
static BUTTON: Atomic<bool> = Atomic.new(false)
static TICK: Atomic<bool> = Atomic.new(false)

async fn read_byte() -> u8 {
    await RX_READY.wait()
    RX.load()
}

async fn read_line(buf: &mut [u8; ..16]) -> u8 {
    buf.clear()
    loop {
        let b = await read_byte()
        if b == 10 { return buf.len() as u8 }
        if buf.push(b).is_none() { return 0 }
    }
}

async fn console() -> never {
    var line: [u8; ..16] = []
    loop {
        let n = await read_line(&mut line)
    }
}

async fn button() { await BUTTON.wait() }

async fn main() {
    spawn console()
    loop {
        select {
            _ = button() => {}
            _ = TICK.wait() => {}
        }
    }
}
