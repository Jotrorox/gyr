// mote: parse
// The example programs from the language concept document, as written
// there (comments trimmed). They name things no file defines; this is a
// syntax test only.

use hal.{gpio, pcint, power, timer}

static changed: Atomic<bool> = Atomic.new(false)

#[isr(PCINT0, budget = 12.cycles())]
fn on_change() { changed.store(true) }

fn main() -> never {
    let led = gpio.pin(PB0).output()
    let btn = gpio.pin(PB2).input(pullup)
    pcint.enable(btn)
    loop {
        power.sleep(Mode.PowerDown, wake_on = [PCINT0])
        if changed.swap(false) {
            timer.delay(20.ms())
            if btn.is_low() { led.toggle() }
        }
    }
}

// Relative links and pools.
struct Node { key: i16, left: ?&<u8 in pool> Node, right: ?&<u8 in pool> Node }
static pool: Pool(Node, 64) = Pool.new()

fn insert(key: i16) {
    if pool.len == 0 {
        pool.push(Node { key: key })
        return
    }
    var cur = &mut pool[1]
    loop {
        if key == cur.key { return }
        let next = if key < cur.key { cur.left } else { cur.right }
        if let Some(n) = next { cur = n; continue }
        let slot = pool.push(Node { key: key })
        if key < cur.key { cur.left = Some(slot) } else { cur.right = Some(slot) }
        return
    }
}

// Concurrency.
async fn read_line(rx: &mut uart.Rx, buf: &mut [u8; ..64]) -> Result<Str, LineError> {
    buf.clear()
    loop {
        let b = await rx.read()
        if b == b'\n' { return Ok(buf.as_str()) }
        buf.push(b).ok_or(LineError.TooLong)?
    }
}

#[pool(4)]
async fn console(rx: &mut uart.Rx, tx: &mut uart.Tx) {
    var line: [u8; ..64] = []
    loop {
        match await read_line(rx, &mut line) {
            Ok(l) => await tx.write(l),
            Err(_) => await tx.write(b"line too long\n"),
        }
    }
}

async fn main() {
    let (tx, rx) = hw.uart0.configure(115200.baud(), tx = GP0, rx =
    GP1).split()
    let btn = gpio.pin(GP2).input(pullup)
    spawn blink(gpio.pin(GP25).output())
    spawn console(&mut rx, &mut tx)
    loop {
        select {
            _ = btn.edge(falling) => power.reset(),
            _ = timer.after(1.h()) => log.info("alive"),
        }
    }
}

trait SpiBus {
    async fn transfer(&mut self, out: u8) -> u8
    async fn write(&mut self, data: &[u8]) { for b in data { await
    self.transfer(b) } }
}

const BAUD = 115200
const UBRR: u16 = comptime (F_CPU / 16 / BAUD - 1)
const CRC_TABLE: [u16; 256] in flash = comptime crc16.build_table(0x1021)
const FONT: [Glyph] in flash = comptime io.read_bytes("font.bin").as([Glyph])

fn sum<T: Int>(xs: &[T]) -> T { xs.fold(0) { a, b => a + b } }
fn Ring(T: type, N: usize) -> type { Queue(T, N) }

// Cores and threads.
core 1 {
    pio_dma_loop(&audio_queue)
}

#[thread] fn worker() {
    loop {
        let job = qget<Job>()
        if job.n < 0 { break }
        qput(Done { n: job.n, digits: count_digits(job.n) })
    }
}

// Tier 2: RP2350.
use ws2812

static frames: shared Spsc<[Rgb; 16], 2> = Spsc.new()

core 1 {
    var strip = ws2812.driver(pin = GP16, count = 16)
    loop { strip.write(&frames.pop().block()) }
}

async fn animate() {
    var hue: u8 = 0
    loop {
        frames.try_push(rainbow(hue, 16))
        hue +%= 3
        await timer.after(16.ms())
    }
}

// Tier 2: ESP32-C6 beacon.
use c.esp_ble as ble
use common.frame

async fn sample(sensor: &mut sht40.Dev, adv: &mut ble.Advertiser, log: &mut
uart.Tx)
-> Result<(), sht40.Error>
{
    var seq: u16 = 0
    loop {
        let t = await sensor.read_celsius()?
        let f = frame.Sample { seq: seq, temp: t, node: "c6-roof" }
        adv.set_payload(f.to_bytes())
        await log.write(bytes.frame(f.to_bytes()))
        seq +%= 1
        await timer.after(5.s())
    }
}

static samples: shared Spsc<frame.Sample, 8> in lp_sram = Spsc.new()

async fn hp_main() -> never {
    var adv = ble.Advertiser.init(name = "mote-temp").expect("ble init")
    if power.wake_cause() == Some(core.lp) {
        while let Some(s) = samples.try_pop() {
        adv.set_payload(s.to_bytes()); await timer.after(200.ms()) }
    } else {
        core.lp.start()
    }
    power.sleep(Mode.DeepSleep, wake_on = [core.lp])
}

// Tier 3: hello and the bridge.
use os.stdout

fn hello() -> u8 {
    stdout.write(b"hello\n")
    0
}

static latest: Watch<frame.Sample> = Watch.new()

async fn reader(rx: &mut uart.Rx) {
    var framed = bytes.Framed(rx, max = 32)
    loop {
        if let Ok(s) = bytes.from_bytes<frame.Sample>(await framed.next()) {
            latest.set(s)
        }
    }
}

async fn bridge() -> never {
    var (_, rx) = hw.uart("/dev/ttyUSB0").configure(115200.baud()).split()
    var listener = net.TcpListener.bind("0.0.0.0:9000").expect("bind")
    spawn reader(&mut rx)
    loop {
        let sock = await listener.accept()
        spawn client(sock).or_else { it.sock.close() }
    }
}

// Tier 2 and 3: web server.
const PAGE: [u8] in flash = comptime io.read_bytes("index.html")

#[pool(64)]
async fn serve(var conn: net.TcpStream) {
    var buf: [u8; ..1024] = []
    while let Ok(req) = await with_timeout(10.s(), http.read_request(&mut
    conn, &mut buf)) {
        match (req.method, req.path) {
            (Get, "/") => await http.respond(&mut conn, 200, "text/html", PAGE),
            (Get, "/temp") => await http.respond_fmt(&mut conn, 200,
                "application/json", "{{\"seq\": {}, \"c\": {}}}",
                latest.get().seq, latest.get().temp),
            _ => await http.respond(&mut conn, 404, "text/plain", "not found"),
        }
        if !req.keep_alive { break }
    }
    conn.close()
}

// GPU shaders.
struct Particle gpu { pos: simd<f32, 2>, vel: simd<f32, 2>, life: f32 }

shader particles {
    uniform frame: Frame
    storage ps: [Particle]
    vertex corner(id: u32, v: u32) -> Position {
        let p = ps[id]
        Position { clip: simd(p.pos, 0.0, 1.0), @color: simd(1.0, p.life, 0.0, 1.0) }
    }
}

async fn gpu_main() -> u8 {
    var win = sdl.window("particles", 1280, 720)
    var gpu = await gpu.open(surface = win.surface())
    var buf = gpu.buffer<Particle>(10_000, storage)
    var frame = Frame { dt: 0.016, gravity: simd(0.0, -9.8), count: 10_000
    }
    while !win.close_requested() {
        sh.dispatch(step, groups = 10_000 / 64 + 1)
        await gpu.present()
    }
    buf.release()
    0
}

program ws2812 {
    clock 8.mhz()
    out data: 1 pin
    in tx: u32 shift left 24
    loop {
        let b = tx.next()
        data = 1
        wait 2
    }
}
