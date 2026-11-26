// mote: check --host linux-aarch64
// i2c-stub's register map, written through hal.linux.i2c (docs/hal_linux.md
// §6): `stub /dev/i2c-N ADDR REG=VALUE…` (hexadecimal) writes each value
// into its register with a two-byte write, which on the SMBus-only stub is
// write-byte-data. run.sh writes a measurement's six bytes where the SHT40
// driver's read finds them: its command 0xFD sets the stub's register
// pointer to 0xFD, and its six receive-bytes read 0xFD, 0xFE, 0xFF and,
// the pointer a byte, 0x00, 0x01, 0x02.
use hal.linux.i2c
use os.env
use os.process
use os.stdio

fn hex(s: &[u8]) -> u32 {
    var v: u32 = 0
    for c in s {
        let d: u32 = if c >= 48 && c <= 57 {
            (c - 48) as u32
        } else if c >= 97 && c <= 102 {
            (c - 87) as u32
        } else if c >= 65 && c <= 70 {
            (c - 55) as u32
        } else {
            0
        }
        v = v * 16 + d
    }
    v
}

fn main() {
    var a: [u8; 64] = [0; 64]
    let n = match env.arg(1, &mut a) {
        Some(k) => k,
        None => {
            stdio.err("usage: stub /dev/i2c-N ADDR REG=VALUE...\n")
            process.exit(2)
        }
    }
    var bus = match i2c.open(&a[0..n]) {
        Ok(b) => b,
        Err(_) => {
            stdio.err("stub: cannot open the adapter\n")
            process.exit(1)
        }
    }
    var w: [u8; 16] = [0; 16]
    let k = match env.arg(2, &mut w) {
        Some(k) => k,
        None => 0,
    }
    let addr = hex(&w[0..k]) as u8
    var i: usize = 3
    var bad = false
    while i < env.count() {
        let m = match env.arg(i, &mut w) {
            Some(m) => m,
            None => 0,
        }
        var eq: usize = 0
        while eq < m && w[eq] != 61 {
            eq += 1
        }
        let reg = hex(&w[0..eq]) as u8
        let val = hex(&w[eq + 1..m]) as u8
        let data: [u8; 2] = [reg, val]
        if i2c.write(&mut bus, addr, &data).block().is_err() {
            bad = true
        }
        i += 1
    }
    i2c.close(bus)
    if bad {
        stdio.err("stub: a write was not acknowledged\n")
        process.exit(1)
    }
}
