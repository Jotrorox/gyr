// hal.linux.i2c: an I2C adapter, /dev/i2c-N (linux/i2c-dev.h;
// docs/hal_linux.md §4), as a hal.traits.I2cBus, so a driver written
// against the trait runs on it unchanged:
//
//     var bus = i2c.open("/dev/i2c-1")?
//     var sensor = sht40.new(&mut bus)
//     let t = sensor.read_celsius().block()?
//
// An adapter that speaks plain I2C (I2C_FUNCS has I2C_FUNC_I2C: every
// SoC controller, a Raspberry Pi's included) takes each transaction as
// one I2C_RDWR ioctl, its struct i2c_msg list the transaction's messages:
// write, read, and write_read's two with a repeated start between them.
// An adapter that speaks only SMBus (i2c-stub, the kernel's simulated
// device, and some PC chipsets) refuses I2C_RDWR (EOPNOTSUPP), and takes
// each transaction as the I2C_SMBUS transfer that puts the same bytes on
// the wire, where there is one (§4.2): a write of one byte is send-byte,
// of two write-byte-data, of three write-word-data, of more an I2C block
// write; a read of one byte is receive-byte; write_read of one byte and
// one, two or up to 32 bytes is read-byte-data, read-word-data or an I2C
// block read. A read of more than one byte alone has no SMBus transfer:
// it is made as that many receive-bytes, a stop and a start between the
// bytes (the bytes the same from a device that streams them, as i2c-stub
// does from its register pointer). Each ioctl waits for the bus: a Bus of
// open's makes it on a thread of its own when an executor runs
// (hal.linux.offload), the task awaiting it parked; a Bus of
// open_blocking's makes it on the spot, for a driver that blocks on its
// bus (`.block()`, as the SHT40's does) in a program that runs an executor,
// which then waits for the transaction (docs/hal_linux.md §2.2).
//
// Every error is I2cError.Nack, the trait's one: the device did not
// answer (ENXIO, EREMOTEIO, ENODEV), or the adapter cannot make the
// transaction.

use hal.host
use hal.host.{Errno, Fd}
use hal.linux
use hal.linux.{Ioctl, Spot}
use hal.linux.offload
use hal.linux.offload.Offload
use hal.traits.I2cError
use os.sys

// The requests (linux/i2c-dev.h: numbers, not _IOC).
pub const I2C_SLAVE: u64 = 0x0703
pub const I2C_FUNCS: u64 = 0x0705
pub const I2C_RDWR: u64 = 0x0707
pub const I2C_SMBUS: u64 = 0x0720

// struct i2c_msg's flag: the message reads.
pub const M_RD: u16 = 0x0001

// I2C_FUNCS' bits (linux/i2c.h).
pub const FUNC_I2C: u64 = 0x1
pub const FUNC_SMBUS_QUICK: u64 = 0x1_0000
pub const FUNC_SMBUS_READ_BYTE: u64 = 0x2_0000
pub const FUNC_SMBUS_WRITE_BYTE: u64 = 0x4_0000
pub const FUNC_SMBUS_READ_BYTE_DATA: u64 = 0x8_0000
pub const FUNC_SMBUS_WRITE_BYTE_DATA: u64 = 0x10_0000
pub const FUNC_SMBUS_READ_WORD_DATA: u64 = 0x20_0000
pub const FUNC_SMBUS_WRITE_WORD_DATA: u64 = 0x40_0000
pub const FUNC_SMBUS_READ_I2C_BLOCK: u64 = 0x400_0000
pub const FUNC_SMBUS_WRITE_I2C_BLOCK: u64 = 0x800_0000

// struct i2c_smbus_ioctl_data's read_write and size (linux/i2c.h).
pub const SMBUS_WRITE: u8 = 0
pub const SMBUS_READ: u8 = 1
pub const SMBUS_QUICK: u32 = 0
pub const SMBUS_BYTE: u32 = 1
pub const SMBUS_BYTE_DATA: u32 = 2
pub const SMBUS_WORD_DATA: u32 = 3
pub const SMBUS_I2C_BLOCK_DATA: u32 = 8
pub const SMBUS_BLOCK_MAX: usize = 32

// The kernel's structs (c: the lp64 ABI's layout; test/hal_linux/layout.mt).
pub struct Msg c {
    pub addr: u16,
    pub flags: u16,
    pub len: u16,
    pub buf: usize,
}

pub struct RdwrData c {
    pub msgs: usize,
    pub nmsgs: u32,
}

pub struct SmbusData c {
    pub read_write: u8,
    pub command: u8,
    pub size: u32,
    pub data: usize,
}

// union i2c_smbus_data: byte (block[0]), word (block[0..2], little-endian)
// or block (block[0] its length, the bytes after it).
pub struct SmbusBlock c {
    pub block: [u8; 34],
}

// An adapter: its descriptor, what I2C_FUNCS says it can do, the address
// I2C_SLAVE last named for its SMBus transfers (0xFFFF: none), and how it
// makes the ioctls that wait for the bus.
pub affine struct Bus<D: Ioctl> {
    fd: Fd,
    funcs: u64,
    slave: u16,
    d: D,
}

fn query(fd: &Fd) -> Result<u64, Errno> {
    var f: u64 = 0
    linux.ioctl(fd, I2C_FUNCS, host.addr_of(&f))?
    Ok(f)
}

// The adapter at path ("/dev/i2c-1"), its transactions awaited.
pub fn open(path: &[u8]) -> Result<Bus<Offload>, Errno> {
    let fd = linux.open(path)?
    match query(&fd) {
        Ok(f) => Ok(Bus { fd: fd, funcs: f, slave: 0xFFFF, d: offload.offload() }),
        Err(e) => {
            let _ = sys.close(fd)
            Err(e)
        }
    }
}

// The same, its transactions made on the spot.
pub fn open_blocking(path: &[u8]) -> Result<Bus<Spot>, Errno> {
    let fd = linux.open(path)?
    match query(&fd) {
        Ok(f) => Ok(Bus { fd: fd, funcs: f, slave: 0xFFFF, d: linux.spot() }),
        Err(e) => {
            let _ = sys.close(fd)
            Err(e)
        }
    }
}

// What the adapter can do (I2C_FUNCS' bits), and whether it speaks plain
// I2C (I2C_RDWR) or only SMBus.
pub fn funcs<D: Ioctl>(b: &Bus<D>) -> u64 { b.funcs }

pub fn plain<D: Ioctl>(b: &Bus<D>) -> bool { b.funcs & FUNC_I2C != 0 }

fn has<D: Ioctl>(b: &Bus<D>, f: u64) -> bool { b.funcs & f == f }

// One I2C_RDWR of msgs[0..n].
async fn rdwr<D: Ioctl>(b: &mut Bus<D>, msgs: &mut [Msg; 2], n: u32) -> Result<(), I2cError> {
    var rq = RdwrData { msgs: host.addr_of(msgs), nmsgs: n }
    let r = await b.d.call(&b.fd, I2C_RDWR, host.addr_of(&rq))
    // the messages and d stay in the task's state until the ioctl is done
    let _ = msgs[0].len as u32 + rq.nmsgs
    match r {
        Ok(_) => Ok(()),
        Err(_) => Err(I2cError.Nack),
    }
}

// One SMBus transfer to addr: I2C_SLAVE first when the address changed.
async fn smbus<D: Ioctl>(b: &mut Bus<D>, addr: u8, rw: u8, command: u8, size: u32, data: &mut SmbusBlock) -> Result<(), I2cError> {
    if b.slave != addr as u16 {
        match linux.ioctl(&b.fd, I2C_SLAVE, addr as usize) {
            Ok(_) => { b.slave = addr as u16 }
            Err(_) => return Err(I2cError.Nack),
        }
    }
    var rq = SmbusData { read_write: rw, command: command, size: size, data: host.addr_of(data) }
    let r = await b.d.call(&b.fd, I2C_SMBUS, host.addr_of(&rq))
    let _ = data.block[0] as u32 + rq.size
    match r {
        Ok(_) => Ok(()),
        Err(_) => Err(I2cError.Nack),
    }
}

fn msg(addr: u8, flags: u16, len: usize, buf: usize) -> Msg {
    Msg { addr: addr as u16, flags: flags, len: len as u16, buf: buf }
}

fn addr_or_0(s: &[u8]) -> usize { if s.len() > 0 { host.addr(s) } else { 0 } }

// hal.traits.I2cBus: a start, addr and the bytes of data, a stop.
pub async fn write<D: Ioctl>(b: &mut Bus<D>, addr: u8, data: &[u8]) -> Result<(), I2cError> {
    if plain(b) {
        var m: [Msg; 2] = [msg(addr, 0, data.len(), addr_or_0(data)), msg(0, 0, 0, 0)]
        return await rdwr(b, &mut m, 1)
    }
    var blk = SmbusBlock { block: [0; 34] }
    let n = data.len()
    if n == 0 && has(b, FUNC_SMBUS_QUICK) {
        return await smbus(b, addr, SMBUS_WRITE, 0, SMBUS_QUICK, &mut blk)
    }
    if n == 1 && has(b, FUNC_SMBUS_WRITE_BYTE) {
        return await smbus(b, addr, SMBUS_WRITE, data[0], SMBUS_BYTE, &mut blk)
    }
    if n == 2 && has(b, FUNC_SMBUS_WRITE_BYTE_DATA) {
        blk.block[0] = data[1]
        return await smbus(b, addr, SMBUS_WRITE, data[0], SMBUS_BYTE_DATA, &mut blk)
    }
    if n == 3 && has(b, FUNC_SMBUS_WRITE_WORD_DATA) {
        blk.block[0] = data[1]
        blk.block[1] = data[2]
        return await smbus(b, addr, SMBUS_WRITE, data[0], SMBUS_WORD_DATA, &mut blk)
    }
    if n >= 2 && n <= SMBUS_BLOCK_MAX + 1 && has(b, FUNC_SMBUS_WRITE_I2C_BLOCK) {
        blk.block[0] = (n - 1) as u8
        var i: usize = 1
        while i < n {
            blk.block[i] = data[i]
            i += 1
        }
        return await smbus(b, addr, SMBUS_WRITE, data[0], SMBUS_I2C_BLOCK_DATA, &mut blk)
    }
    Err(I2cError.Nack)
}

// hal.traits.I2cBus: a start, addr, buf.len() bytes read, a stop.
pub async fn read<D: Ioctl>(b: &mut Bus<D>, addr: u8, buf: &mut [u8]) -> Result<(), I2cError> {
    if plain(b) {
        var m: [Msg; 2] = [msg(addr, M_RD, buf.len(), addr_or_0(buf)), msg(0, 0, 0, 0)]
        let r = await rdwr(b, &mut m, 1)
        return r
    }
    var blk = SmbusBlock { block: [0; 34] }
    if buf.len() == 0 && has(b, FUNC_SMBUS_QUICK) {
        return await smbus(b, addr, SMBUS_READ, 0, SMBUS_QUICK, &mut blk)
    }
    if !has(b, FUNC_SMBUS_READ_BYTE) {
        return Err(I2cError.Nack)
    }
    var i: usize = 0
    while i < buf.len() {
        await smbus(b, addr, SMBUS_READ, 0, SMBUS_BYTE, &mut blk)?
        buf[i] = blk.block[0]
        i += 1
    }
    Ok(())
}

// hal.traits.I2cBus: the write, a repeated start, the read, a stop.
pub async fn write_read<D: Ioctl>(b: &mut Bus<D>, addr: u8, data: &[u8], buf: &mut [u8]) -> Result<(), I2cError> {
    if plain(b) {
        var m: [Msg; 2] = [msg(addr, 0, data.len(), addr_or_0(data)), msg(addr, M_RD, buf.len(), addr_or_0(buf))]
        return await rdwr(b, &mut m, 2)
    }
    var blk = SmbusBlock { block: [0; 34] }
    let n = buf.len()
    if data.len() == 1 {
        if n == 1 && has(b, FUNC_SMBUS_READ_BYTE_DATA) {
            await smbus(b, addr, SMBUS_READ, data[0], SMBUS_BYTE_DATA, &mut blk)?
            buf[0] = blk.block[0]
            return Ok(())
        }
        if n == 2 && has(b, FUNC_SMBUS_READ_WORD_DATA) {
            await smbus(b, addr, SMBUS_READ, data[0], SMBUS_WORD_DATA, &mut blk)?
            buf[0] = blk.block[0]
            buf[1] = blk.block[1]
            return Ok(())
        }
        if n >= 1 && n <= SMBUS_BLOCK_MAX && has(b, FUNC_SMBUS_READ_I2C_BLOCK) {
            blk.block[0] = n as u8
            await smbus(b, addr, SMBUS_READ, data[0], SMBUS_I2C_BLOCK_DATA, &mut blk)?
            var i: usize = 0
            while i < n {
                buf[i] = blk.block[i + 1]
                i += 1
            }
            return Ok(())
        }
    }
    Err(I2cError.Nack)
}

// The descriptor's number (for a program's own ioctls).
pub fn raw<D: Ioctl>(b: &Bus<D>) -> i32 { host.fd_raw(&b.fd) }

// The closer.
pub fn close<D: Ioctl>(b: Bus<D>) {
    let Bus { fd: fd, funcs: f, slave: s, d: d } = b
    let _ = sys.close(fd)
}
