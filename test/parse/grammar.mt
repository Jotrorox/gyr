// mote: parse
// Every Phase 1 construct at least once. The expected output is the
// canonical print; the round-trip unit test reparses it.

use hal.{gpio, timer}
use std.{net, bytes.frame}
use c.esp_ble as ble
pub use drivers.sht40

// Constants, statics, placement.
const BAUD = 115_200
pub const UBRR: u16 = comptime (F_CPU / 16 / BAUD - 1)
const CRC_TABLE: [u16; 256] in flash = comptime crc16.build_table(0x1021)
static var buf: [u8; 64] = undefined
static shared var log: [u8; >..] = []
static frames: shared Spsc<[Rgb; 16], 2> = Spsc.new()
static pool: Pool(Node, 64) = Pool.new()

// Structs: layouts, affine, every array and reference form.
struct Point { x: i16, y: i16 }
pub struct Header wire {
    pub magic: u16be,
    len: varint,
    body: [u8],
}
struct Regs c { ctrl: u32, status: u32 }
struct Packed packed { a: u8, b: u16 }
struct Frame gpu { dt: f32, gravity: simd<f32, 2>, count: u32 }
affine struct File { fd: i32 }
struct Arrays {
    fixed: [u8; 4],
    frozen: [u8],
    capped: [u8; ..64],
    grow: [Item; >..],
    shrink: [Item; >..<],
}
struct Refs<T: Int> {
    r: &T,
    m: &mut T,
    o: ?&T,
    f: &flash [u8],
    mm: &mut mapped [u8],
    link: &<u16> Node,
    slot: ?&<u8 in pool> Node,
    opt: ?u8,
    func: fn(u8, u8) -> u8,
    unit: (),
    pair: (u8, i16),
    shape: Shape..,
    bits: bits(u8) { ready: 1, mode: 2, _: 5 },
}

// Enums: fixed mode with payloads.
enum Shape {
    Circle { r: q<8, 8> },
    Rect(u8, u8),
    Dot,
}
enum Code { Ok = 0, Busy = 1, Fault = 0xff }

type Byte = u8
type Ring<T> = Queue<T, 16>

trait SpiBus {
    async fn transfer(&mut self, out: u8) -> u8
    async fn write(&mut self, data: &[u8]) {
        for b in data { await self.transfer(b) }
    }
}

trait Shape2 { fn area(self) -> u32 }

extern "C" fn puts(s: &[u8]) -> i32

// Functions: generics, var parameters, type functions, the return type on
// the next line.
fn sum<T: Int>(xs: &[T]) -> T {
    var total: T = 0
    for x in xs { total += x }
    total
}

fn Fifo(T: type, N: usize) -> type { [T; ..N] }

async fn sample(var seq: u16, sensor: &mut sht40.Dev)
    -> Result<(), sht40.Error>
{
    let t = await sensor.read_celsius()?
    seq +%= 1
}

#[isr(TIMER0_OVF, budget = 40.cycles())]
#[ram]
fn tick() { ticks.add(1) }

#[pool(dynamic, stack = clients)]
async fn client(var sock: net.TcpStream) {
    loop {
        let s = await latest.changed()
        if (await sock.write(bytes.frame(s.to_bytes()))).is_err() { break }
    }
    sock.close()
}

// Expressions and statements.
fn exprs(a: u8, b: u8) -> u8 {
    let w = (a << 2) >> 1 & ~a ^ b | 1
    let c = a +% b -% 1 *% 2
    let d = a +? 1
    let e = !(a == b) && a != 0 || a <= b
    let f = -a as i16 as u16
    let g = [1, 2, 3][a]
    let h = [0; 16]
    let t = pair.0.1
    let r = 0..10
    let s = ..n
    let u = (a, b)
    let one = (a,)
    let unit = ()
    let long = a +
        b *
        c
    let call = configure(
        mode = 0,
        clock = 4.mhz(),
    )
    let n = Node { key: k, left: None }
    let p = frame.Sample { seq: seq, temp: t, node: "c6-roof" }
    let empty = Point {}
    let job = qget<Job>()
    let s2 = bytes.from_bytes<frame.Sample>(raw)
    let k = if a < b { a } else if a > b { b } else { 0 }
    let x = comptime io.read_bytes("font.bin").as([Glyph])
    let v = 3.3.v()
    let byte = b'\n'
    let text = b"line\n"
    let yes = true
    var cur = &mut pool[1]
    let rr = &&x
    let fut = f().await
    a = 1; b = 2
    x.y.z = 3
    buf[0] |= 0x80
    a
}

fn control(xs: &[u8]) -> u8 {
    if let Some(n) = next { cur = n }
    while let Ok(req) = await http.read_request(&mut conn) { serve(req) }
    while !done() { step() }
    for (i, x) in xs.enumerate() { use_it(i, x) }
    let v = loop { break 3 }
    loop {
        if ready() { continue }
        break
    }
    match path {
        "/" => index(),
        "/temp" | "/t" => temp(),
        _ => not_found(),
    }
    match xs {
        [] => 0,
        [b'G', b'E', b'T', ..rest] => get(rest),
        [first, ..] if first > 0x7f => first,
        [_, _] => 2,
    }
    match code {
        0..9 => small(),
        -1 => negative(),
        Shape.Circle { r } => r,
        Shape.Rect(w, h) => w * h,
        (Get, "/") => {
            log()
            home()
        }
        Code.Ok => 0,
    }
    return Error.BadAge from load
}

async fn tasks() {
    spawn blink(gpio.pin(GP25).output())
    spawn client(sock).or_else { it.sock.close() }
    await spawn serve(conn)
    let h = spawn worker()
    await h
    select {
        _ = btn.edge(falling) => power.reset(),
        msg = rx.recv() => {
            handle(msg)
        }
    }
    let evens = xs.filter() { it % 2 == 0 }
    sort(xs) { a, b => a > b }
    TCCR0A.set { wgm0 = 3 }
    items.each { item =>
        log(item)
        count += 1
    }
}

// Opaque blocks, kept as tokens for the stdlib parsers.
program ws2812 {
    clock 8.mhz()
    out data: 1 pin
    loop { let b = tx.next(); data = 1; wait 2 }
}

shader particles {
    uniform frame: Frame
    compute step(id: u32) workgroup 64 { ps[id].life -= frame.dt }
}

core 1 { pio_dma_loop(&audio_queue) }

fn starts_lp() {
    core lp { async fn main() { loop {} } }
    core.lp.start()
}
