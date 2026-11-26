// hal.linux.gpio: a line of a GPIO chip, /dev/gpiochipN, through the
// character device's v2 ioctls (linux/gpio.h; docs/hal_linux.md §3): an
// Output or an Input, with hal.gpio's names (set_high, set_low, set,
// toggle, is_high, is_low, edge, release, close), so code written
// against hal.traits' OutputPin and InputPin runs on both.
//
//     var led = gpio.output("/dev/gpiochip0", 17, false)?
//     led.set_high()
//     var btn = gpio.input("/dev/gpiochip0", 27, gpio.Pull.Up)?
//     let e = await btn.edge(gpio.Edge.Falling)?
//
// A line is requested with GPIO_V2_GET_LINE_IOCTL, which gives a
// descriptor of its own; its value is set and read with
// GPIO_V2_LINE_SET_VALUES_IOCTL and GPIO_V2_LINE_GET_VALUES_IOCTL, on the
// spot (they do not wait). An input is requested with both edges detected,
// and edge() reads the line's next struct gpio_v2_line_event: one io_uring
// read where the wake source is io_uring and an executor runs, else a wait
// for the descriptor (os.wake.ready) and a read.

use exec.event
use hal.host
use hal.host.{Errno, Fd, fd_from_raw}
use hal.linux
use os.sys
use os.wake
use os.wake.Interest

// The requests (linux/gpio.h: _IOWR(0xB4, nr, struct)).
pub const GET_LINE: u64 = 0xC250_B407
pub const SET_CONFIG: u64 = 0xC110_B40D
pub const GET_VALUES: u64 = 0xC010_B40E
pub const SET_VALUES: u64 = 0xC010_B40F
pub const GET_CHIPINFO: u64 = 0x8044_B401

// enum gpio_v2_line_flag.
pub const FLAG_ACTIVE_LOW: u64 = 0x2
pub const FLAG_INPUT: u64 = 0x4
pub const FLAG_OUTPUT: u64 = 0x8
pub const FLAG_EDGE_RISING: u64 = 0x10
pub const FLAG_EDGE_FALLING: u64 = 0x20
pub const FLAG_OPEN_DRAIN: u64 = 0x40
pub const FLAG_BIAS_PULL_UP: u64 = 0x100
pub const FLAG_BIAS_PULL_DOWN: u64 = 0x200
pub const FLAG_BIAS_DISABLED: u64 = 0x400

// enum gpio_v2_line_attr_id's OUTPUT_VALUES; enum gpio_v2_line_event_id.
pub const ATTR_OUTPUT_VALUES: u32 = 2
pub const EVENT_RISING: u32 = 1
pub const EVENT_FALLING: u32 = 2

// The kernel's structs, laid out as C lays them (c: the lp64 ABI's
// alignment), sizes and offsets checked against the headers by
// test/hal_linux/layout.mt.
pub struct LineAttribute c {
    pub id: u32,
    pub padding: u32,
    // the union's flags, values or debounce_period_us (u32): one u64
    pub value: u64,
}

pub struct ConfigAttribute c {
    pub attr: LineAttribute,
    pub mask: u64,
}

pub struct LineConfig c {
    pub flags: u64,
    pub num_attrs: u32,
    pub padding: [u32; 5],
    pub attrs: [ConfigAttribute; 10],
}

pub struct LineRequest c {
    pub offsets: [u32; 64],
    pub consumer: [u8; 32],
    pub config: LineConfig,
    pub num_lines: u32,
    pub event_buffer_size: u32,
    pub padding: [u32; 5],
    pub fd: i32,
}

pub struct LineValues c {
    pub bits: u64,
    pub mask: u64,
}

pub struct LineEvent c {
    pub timestamp_ns: u64,
    pub id: u32,
    pub offset: u32,
    pub seqno: u32,
    pub line_seqno: u32,
    pub padding: [u32; 6],
}

pub struct ChipInfo c {
    pub name: [u8; 32],
    pub label: [u8; 32],
    pub lines: u32,
}

// An input's bias, hal.gpio's names: none (the line as the board leaves
// it), pull-up, pull-down.
pub enum Pull { Floating, Up, Down }

// What edge() waits for: a change either way, or one way.
pub enum Edge { Change, Rising, Falling }

// One edge: which way, the kernel's timestamp (CLOCK_MONOTONIC, ns), and
// its sequence number on the line (a gap: events the buffer dropped).
pub struct EdgeEvent {
    pub rising: bool,
    pub timestamp_ns: u64,
    pub seqno: u32,
}

// A requested line, driven or read: its descriptor (the request's).
pub affine struct Output { fd: Fd, pub line: u32 }

pub affine struct Input { fd: Fd, pub line: u32 }

// The request of one line with flags (and its first value, for an output),
// made on the chip at chip ("/dev/gpiochip0"): the line's descriptor.
fn request(chip: &[u8], line: u32, flags: u64, high: bool) -> Result<Fd, Errno> {
    let c = linux.open(chip)?
    var r = LineRequest {
        offsets: [0; 64],
        consumer: [0; 32],
        config: LineConfig {
            flags: flags,
            num_attrs: 0,
            padding: [0; 5],
            attrs: [ConfigAttribute { attr: LineAttribute { id: 0, padding: 0, value: 0 }, mask: 0 }; 10],
        },
        num_lines: 1,
        event_buffer_size: 0,
        padding: [0; 5],
        fd: 0,
    }
    r.offsets[0] = line
    let name = "mote"
    var i: usize = 0
    while i < name.len() {
        r.consumer[i] = name[i]
        i += 1
    }
    if flags & FLAG_OUTPUT != 0 {
        r.config.num_attrs = 1
        r.config.attrs[0].attr.id = ATTR_OUTPUT_VALUES
        r.config.attrs[0].attr.value = if high { 1 } else { 0 }
        r.config.attrs[0].mask = 1
    }
    let res = linux.ioctl(&c, GET_LINE, host.addr_of(&r))
    let _ = sys.close(c)
    res?
    Ok(fd_from_raw(r.fd))
}

// The line as an output driven high or low.
pub fn output(chip: &[u8], line: u32, high: bool) -> Result<Output, Errno> {
    let fd = request(chip, line, FLAG_OUTPUT, high)?
    Ok(Output { fd: fd, line: line })
}

// The same as an open-drain output (driven low, or let go).
pub fn output_open_drain(chip: &[u8], line: u32, high: bool) -> Result<Output, Errno> {
    let fd = request(chip, line, FLAG_OUTPUT | FLAG_OPEN_DRAIN, high)?
    Ok(Output { fd: fd, line: line })
}

// The line as an input with its bias, both edges detected (edge()).
pub fn input(chip: &[u8], line: u32, pull: Pull) -> Result<Input, Errno> {
    let bias = match pull {
        Pull.Floating => 0,
        Pull.Up => FLAG_BIAS_PULL_UP,
        Pull.Down => FLAG_BIAS_PULL_DOWN,
    }
    let fd = request(chip, line, FLAG_INPUT | FLAG_EDGE_RISING | FLAG_EDGE_FALLING | bias, false)?
    Ok(Input { fd: fd, line: line })
}

// The number of lines of the chip at chip, and its name into name (the
// bytes copied: "gpiochip0").
pub fn lines(chip: &[u8], name: &mut [u8]) -> Result<u32, Errno> {
    let c = linux.open(chip)?
    var info = ChipInfo { name: [0; 32], label: [0; 32], lines: 0 }
    let res = linux.ioctl(&c, GET_CHIPINFO, host.addr_of(&info))
    let _ = sys.close(c)
    res?
    var i: usize = 0
    while i < name.len() && i < 32 && info.name[i] != 0 {
        name[i] = info.name[i]
        i += 1
    }
    Ok(info.lines)
}

fn get(fd: &Fd) -> Result<bool, Errno> {
    var v = LineValues { bits: 0, mask: 1 }
    linux.ioctl(fd, GET_VALUES, host.addr_of(&v))?
    Ok(v.bits & 1 != 0)
}

// ---- an output --------------------------------------------------------------------

// Drives the line: Err only when the request's descriptor is gone.
pub fn write(o: &Output, high: bool) -> Result<(), Errno> {
    var v = LineValues { bits: if high { 1 } else { 0 }, mask: 1 }
    linux.ioctl(&o.fd, SET_VALUES, host.addr_of(&v))?
    Ok(())
}

// The value it drives.
pub fn level(o: &Output) -> Result<bool, Errno> { get(&o.fd) }

// hal.gpio's names (hal.traits.OutputPin): an error is dropped, as a
// part's register store has none.
pub fn set(o: &Output, high: bool) { let _ = write(o, high) }

pub fn set_high(o: &Output) { let _ = write(o, true) }

pub fn set_low(o: &Output) { let _ = write(o, false) }

pub fn toggle(o: &Output) {
    match level(o) {
        Ok(h) => { let _ = write(o, !h) }
        Err(_) => {}
    }
}

// The closer: the line given back to the kernel.
pub fn release(o: Output) {
    let Output { fd: fd, line: line } = o
    let _ = sys.close(fd)
}

// ---- an input ---------------------------------------------------------------------

// The line's level.
pub fn read(i: &Input) -> Result<bool, Errno> { get(&i.fd) }

// hal.gpio's names (hal.traits.InputPin): false when the line cannot be
// read.
pub fn is_high(i: &Input) -> bool {
    match get(&i.fd) {
        Ok(h) => h,
        Err(_) => false,
    }
}

pub fn is_low(i: &Input) -> bool {
    match get(&i.fd) {
        Ok(h) => !h,
        Err(_) => false,
    }
}

const F_GETFL: i32 = 3
const F_SETFL: i32 = 4

// The events the kernel queued before the wait, dropped (edges before the
// wait do not count, as on a part): the descriptor read until EAGAIN with
// O_NONBLOCK on, then as it was (io_uring honours O_NONBLOCK, and a read
// it submits must wait).
fn drain(fd: &Fd) {
    let fl = match sys_fcntl(fd, F_GETFL, 0) {
        Ok(f) => f as i64,
        Err(_) => return,
    }
    let _ = sys_fcntl(fd, F_SETFL, fl | sys.O_NONBLOCK as i64)
    var b: [u8; 48] = [0; 48]
    loop {
        match sys.read(fd, &mut b) {
            Ok(n) => if n == 0 { break },
            Err(e) => if e.code != sys.EINTR { break },
        }
    }
    let _ = sys_fcntl(fd, F_SETFL, fl)
}

fn le32(b: &[u8; 48], at: usize) -> u32 {
    b[at] as u32 | (b[at + 1] as u32) << 8 | (b[at + 2] as u32) << 16 | (b[at + 3] as u32) << 24
}

// The next struct gpio_v2_line_event of the line.
async fn next_event(fd: &Fd, b: &mut [u8; 48]) -> Result<(), Errno> {
    if host.wake_ring() {
        if event.executor() {
            let n = await wake.read(fd, b, wake.AT_POSITION)?
            if n == 48 {
                return Ok(())
            }
            return Err(Errno { code: 5 })
        }
    }
    loop {
        await wake.ready(fd, Interest.Read)?
        match sys.read(fd, b) {
            Ok(n) => {
                if n == 48 {
                    return Ok(())
                }
                return Err(Errno { code: 5 })
            }
            Err(e) => if e.code != sys.EINTR && e.code != sys.EAGAIN { return Err(e) },
        }
    }
}

// Waits for the line's next edge of kind e, from now on.
pub async fn edge(i: &Input, e: Edge) -> Result<EdgeEvent, Errno> {
    drain(&i.fd)
    var b: [u8; 48] = [0; 48]
    loop {
        await next_event(&i.fd, &mut b)?
        let rising = le32(&b, 8) == EVENT_RISING
        let want = match e {
            Edge.Change => true,
            Edge.Rising => rising,
            Edge.Falling => !rising,
        }
        if want {
            var ts: u64 = 0
            var k: usize = 8
            while k > 0 {
                k -= 1
                ts = ts << 8 | b[k] as u64
            }
            return Ok(EdgeEvent { rising: rising, timestamp_ns: ts, seqno: le32(&b, 20) })
        }
    }
}

// The closer.
pub fn close(i: Input) {
    let Input { fd: fd, line: line } = i
    wake.disarm(&fd)
    let _ = sys.close(fd)
}
