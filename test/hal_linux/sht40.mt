// mote: check --host linux-aarch64
// The SHT40 driver, unchanged, over hal.linux.i2c on a kernel I2C adapter
// (docs/hal_linux.md §6): run.sh loads i2c-stub with a device at 0x44 and
// writes the six bytes of a measurement into its registers (stub.mt), then
// runs this, which reads the sensor as tests/sim.mt does against MockI2c:
// the command 0xFD, then six bytes (the temperature's word and CRC, the
// humidity's), each checked. Argument 1 is the adapter. No executor: each
// transaction is an ioctl on the spot (sht40_async.mt: from a task).
use fmt.sink
use hal.linux.i2c
use os.env
use os.stdio
use sht40

fn show(r: Result<sht40.Reading, sht40.Error>) {
    var out = stdio.stdout()
    match r {
        Ok(v) => { let _ = sink.print(&mut out, "{} C {} %RH\n", v.celsius, v.humidity) }
        Err(e) => {
            if e == sht40.Error.Crc {
                stdio.out("CRC error\n")
            } else {
                stdio.out("no sensor (NACK)\n")
            }
        }
    }
}

fn main() {
    var path: [u8; 64] = [0; 64]
    let n = match env.arg(1, &mut path) {
        Some(k) => k,
        None => {
            stdio.err("usage: sht40 /dev/i2c-N\n")
            return
        }
    }
    var bus = match i2c.open(&path[0..n]) {
        Ok(b) => b,
        Err(e) => {
            var out = stdio.stdout()
            let _ = sink.print(&mut out, "open: errno {}\n", e.code)
            return
        }
    }
    if i2c.plain(&bus) {
        stdio.out("adapter: I2C (I2C_RDWR)\n")
    } else {
        stdio.out("adapter: SMBus only (I2C_SMBUS)\n")
    }
    var sensor = sht40.new(&mut bus)
    show(sensor.read().block())
    i2c.close(bus)
}
