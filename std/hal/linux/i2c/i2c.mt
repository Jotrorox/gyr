// hal.linux.i2c: Linux I2C bus (/dev/i2c-N) implementing hal.traits.I2cBus
// (docs/hosted_hal.md, Task 80). Uses the atomic I2C_RDWR ioctl with struct
// i2c_msg and struct i2c_rdwr_ioctl_data so bus drivers like std.drivers.sht40
// run completely unchanged on Linux boards (e.g. Raspberry Pi) without touching
// bare-metal registers. I2C_RDWR ioctls use thread.blocking offload semantics
// because Linux io_uring cannot submit arbitrary I2C controller ioctls.

use hal.host.{Errno, Fd, HostOs, fd_raw as raw_of}
use hal.traits.I2cError
use os.sys

// Linux include/uapi/linux/i2c-dev.h and linux/i2c.h constants.
pub const I2C_RDWR: usize = 0x0707
pub const I2C_M_RD: u16 = 0x0001

// 64-bit ABI struct sizes:
//   struct i2c_msg { u16 addr; u16 flags; u16 len; u16 _pad; u8 *buf; } = 16 B
//   struct i2c_rdwr_ioctl_data { struct i2c_msg *msgs; u32 nmsgs; u32 _pad; } = 16 B
pub const I2C_MSG_SIZE: usize = 16
pub const I2C_RDWR_DATA_SIZE: usize = 16

pub struct I2cMsg {
    pub addr: u16,
    pub flags: u16,
    pub len: u16,
    pub buf_addr: u64,
}

pub struct I2cRdwrData {
    pub msgs_addr: u64,
    pub nmsgs: u32,
}

pub affine struct I2cDev {
    fd: Fd,
}

fn put_u16le(b: &mut [u8], off: usize, v: u16) {
    b[off] = (v & 0xFF) as u8
    b[off + 1] = ((v >> 8) & 0xFF) as u8
}

fn put_u32le(b: &mut [u8], off: usize, v: u32) {
    b[off] = (v & 0xFF) as u8
    b[off + 1] = ((v >> 8) & 0xFF) as u8
    b[off + 2] = ((v >> 16) & 0xFF) as u8
    b[off + 3] = ((v >> 24) & 0xFF) as u8
}

fn put_u64le(b: &mut [u8], off: usize, v: u64) {
    var i: usize = 0
    while i < 8 {
        b[off + i] = ((v >> (i * 8)) & 0xFF) as u8
        i += 1
    }
}

fn encode_msg(m: &I2cMsg, out: &mut [u8], off: usize) {
    put_u16le(out, off, m.addr)
    put_u16le(out, off + 2, m.flags)
    put_u16le(out, off + 4, m.len)
    put_u16le(out, off + 6, 0)
    put_u64le(out, off + 8, m.buf_addr)
}

fn encode_rdwr(data: &I2cRdwrData, out: &mut [u8; 16]) {
    put_u64le(out, 0, data.msgs_addr)
    put_u32le(out, 8, data.nmsgs)
    put_u32le(out, 12, 0)
}

// Opens a Linux I2C adapter device such as "/dev/i2c-1".
pub fn open(bus_path: Str) -> Result<I2cDev, Errno> {
    match HOST.os {
        HostOs.Linux => {}
        _ => return Err(sys.enotsup()),
    }
    let fd = sys.os_open(bus_path, sys.O_RDWR | sys.o_cloexec(), 0)?
    Ok(I2cDev { fd: fd })
}

// hal.traits.I2cBus.write: single-message I2C_RDWR write transaction.
pub async fn write(d: &mut I2cDev, addr: u8, data: &[u8]) -> Result<(), I2cError> {
    var msgs: [u8; 16] = [0; 16]
    let m = I2cMsg {
        addr: addr as u16,
        flags: 0,
        len: data.len() as u16,
        buf_addr: if data.len() > 0 { sys.os_addr_of_bytes(data) as u64 } else { 0 },
    }
    encode_msg(&m, &mut msgs, 0)
    var ioctl_data: [u8; 16] = [0; 16]
    let rdwr = I2cRdwrData {
        msgs_addr: sys.os_addr_of_bytes(&msgs) as u64,
        nmsgs: 1,
    }
    encode_rdwr(&rdwr, &mut ioctl_data)
    match sys.os_ioctl_buf(&d.fd, I2C_RDWR, &mut ioctl_data) {
        Ok(_) => Ok(()),
        Err(_) => Err(I2cError.Nack),
    }
}

// hal.traits.I2cBus.read: single-message I2C_RDWR read transaction (I2C_M_RD).
pub async fn read(d: &mut I2cDev, addr: u8, buf: &mut [u8]) -> Result<(), I2cError> {
    var msgs: [u8; 16] = [0; 16]
    let m = I2cMsg {
        addr: addr as u16,
        flags: I2C_M_RD,
        len: buf.len() as u16,
        buf_addr: if buf.len() > 0 { sys.os_addr_of_mut_bytes(buf) as u64 } else { 0 },
    }
    encode_msg(&m, &mut msgs, 0)
    var ioctl_data: [u8; 16] = [0; 16]
    let rdwr = I2cRdwrData {
        msgs_addr: sys.os_addr_of_bytes(&msgs) as u64,
        nmsgs: 1,
    }
    encode_rdwr(&rdwr, &mut ioctl_data)
    match sys.os_ioctl_buf(&d.fd, I2C_RDWR, &mut ioctl_data) {
        Ok(_) => Ok(()),
        Err(_) => Err(I2cError.Nack),
    }
}

// hal.traits.I2cBus.write_read: combined two-message I2C_RDWR transaction
// with a repeated START between the write and the read.
pub async fn write_read(
    d: &mut I2cDev,
    addr: u8,
    data: &[u8],
    buf: &mut [u8],
) -> Result<(), I2cError> {
    var msgs: [u8; 32] = [0; 32]
    let w = I2cMsg {
        addr: addr as u16,
        flags: 0,
        len: data.len() as u16,
        buf_addr: if data.len() > 0 { sys.os_addr_of_bytes(data) as u64 } else { 0 },
    }
    let r = I2cMsg {
        addr: addr as u16,
        flags: I2C_M_RD,
        len: buf.len() as u16,
        buf_addr: if buf.len() > 0 { sys.os_addr_of_mut_bytes(buf) as u64 } else { 0 },
    }
    encode_msg(&w, &mut msgs, 0)
    encode_msg(&r, &mut msgs, I2C_MSG_SIZE)
    var ioctl_data: [u8; 16] = [0; 16]
    let rdwr = I2cRdwrData {
        msgs_addr: sys.os_addr_of_bytes(&msgs) as u64,
        nmsgs: 2,
    }
    encode_rdwr(&rdwr, &mut ioctl_data)
    match sys.os_ioctl_buf(&d.fd, I2C_RDWR, &mut ioctl_data) {
        Ok(_) => Ok(()),
        Err(_) => Err(I2cError.Nack),
    }
}

pub fn fd_raw(d: &I2cDev) -> i32 {
    raw_of(&d.fd)
}

pub fn close(d: I2cDev) -> Result<(), Errno> {
    let I2cDev { fd } = d
    let _ = sys.os_close_fd(fd)?
    Ok(())
}
