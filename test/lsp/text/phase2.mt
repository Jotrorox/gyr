// mote: check --target rp2350
// Phase 2's pieces in one file for the RP2350 (lsp/phase2.lsp): a
// variable-mode enum (docs/enums.md), a program for the PIO engine
// (docs/program.md) and the full executor's primitives (docs/exec.md
// §14, the part's default): the session opens it, edits it and must see
// no diagnostic but the one it makes.
use exec.full.{Channel, Mutex, with_timeout}
use hal.{gpio, timer}

enum Shape { Circle { r: u16 }, Rect { w: u16, h: u16 }, Dot }

static var shapes: [Shape..; ..8] = []
static CH: Channel<u8, 4> = Channel.new()
static MX: Mutex<u16> = Mutex.new()

program ws2812 {
    clock 8.mhz()
    out data: 1 pin
    in  tx: u32 shift left 24
    loop {
        let b = tx.next()
        data = 1
        wait 2
        data = b
        wait 3
        data = 0
        wait 1
    }
}

fn area() -> u16 {
    var a: u16 = 0
    for s in &shapes {
        match s {
            Shape.Circle { r } => { a += 3 * r * r }
            Shape.Rect { w, h } => { a += w * h }
            Shape.Dot => {}
        }
    }
    a
}

async fn producer() -> never {
    var n: u8 = 0
    loop {
        await CH.send(n)
        n +%= 1
        await timer.after(10.ms())
    }
}

async fn main() -> never {
    shapes.push(Shape.Circle { r: 2 })
    shapes.push(Shape.Rect { w: 3, h: 4 })
    shapes.push(Shape.Dot)
    let strip = ws2812.load(data = GPIO16).start()
    spawn producer()
    loop {
        match await with_timeout(50.ms(), CH.recv()) {
            Ok(v) => {
                let g = await MX.lock()
                let p = g.value()
                p = area() + v as u16
                g.release()
                await strip.tx.push(0xa5c30f00)
            }
            Err(_) => {}
        }
    }
}
