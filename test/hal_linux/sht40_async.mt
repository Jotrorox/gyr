// mote: check --host linux-aarch64
// hal.linux.i2c from tasks of the full executor (docs/hal_linux.md §6).
// The SHT40 driver blocks on its bus (`.block()`), which in a program that
// runs an executor needs a bus that never suspends: open_blocking's, whose
// ioctls are made on the spot. Then the transfers the driver does not use,
// awaited on open's bus, each ioctl on a thread of its own
// (thread.blocking) while a second task ticks: the stub's registers read
// back through write_read (read-byte-data, read-word-data, an I2C block
// read), a three-byte write (write-word-data), and an address nothing
// answers.
use exec.full
use fmt.sink
use hal.linux.i2c
use hal.linux.offload
use hal.timer
use os.env
use os.stdio
use sht40

static var TICKS: u32 = 0

async fn ticker() {
    for _ in 0..3 {
        await timer.after(1.ms())
        TICKS += 1
    }
}

async fn main() {
    var out = stdio.stdout()
    var path: [u8; 64] = [0; 64]
    let n = match env.arg(1, &mut path) {
        Some(k) => k,
        None => return,
    }
    var sb = match i2c.open_blocking(&path[0..n]) {
        Ok(b) => b,
        Err(e) => {
            let _ = sink.print(&mut out, "open: errno {}\n", e.code)
            return
        }
    }
    var sensor = sht40.new(&mut sb)
    match await sensor.read() {
        Ok(v) => { let _ = sink.print(&mut out, "{} C {} %RH\n", v.celsius, v.humidity) }
        Err(e) => { let _ = sink.print(&mut out, "error {}\n", e == sht40.Error.Crc) }
    }
    i2c.close(sb)
    let _ = sink.print(&mut out, "ioctls on threads of their own: {}\n", offload.count())
    var bus = match i2c.open(&path[0..n]) {
        Ok(b) => b,
        Err(e) => {
            let _ = sink.print(&mut out, "open: errno {}\n", e.code)
            return
        }
    }
    let tick = spawn ticker()
    // the stub's registers 0xFD.. as the loader left them
    let reg: [u8; 1] = [0xFD]
    var one: [u8; 1] = [0]
    var two: [u8; 2] = [0; 2]
    var three: [u8; 3] = [0; 3]
    let a = await i2c.write_read(&mut bus, 0x44, &reg, &mut one)
    let b = await i2c.write_read(&mut bus, 0x44, &reg, &mut two)
    let c = await i2c.write_read(&mut bus, 0x44, &reg, &mut three)
    let _ = sink.print(&mut out, "byte {} {}, word {} {} {}, block {} {} {} {}\n", a.is_ok(), one[0], b.is_ok(), two[0], two[1], c.is_ok(), three[0], three[1], three[2])
    // a word written into register 0x10, read back as two bytes
    let w: [u8; 3] = [0x10, 0xAB, 0xCD]
    let d = await i2c.write(&mut bus, 0x44, &w)
    let r10: [u8; 1] = [0x10]
    let e = await i2c.write_read(&mut bus, 0x44, &r10, &mut two)
    let _ = sink.print(&mut out, "word written {}, read {} {} {}\n", d.is_ok(), e.is_ok(), two[0], two[1])
    // nothing at 0x50
    let f = await i2c.write(&mut bus, 0x50, &w)
    let _ = sink.print(&mut out, "0x50 answers: {}\n", f.is_ok())
    let _ = await tick.unwrap()
    let _ = sink.print(&mut out, "the executor ticked meanwhile: {}\n", TICKS == 3)
    let _ = sink.print(&mut out, "ioctls on threads of their own: {}\n", offload.count())
    i2c.close(bus)
}
