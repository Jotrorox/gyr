// I2C0 on an ESP part as an I2C master (docs/manifest.md §24.6): the
// ESP32-C3's I2C controller behind hal.traits.I2cBus, at 100 kHz, SDA and
// SCL on any two pins through the GPIO matrix, open drain with the pads'
// pull-ups (a board adds its own, as the SHT40's breakout does):
//
//     var bus = i2c.i2c(GPIO5, GPIO6)
//     var sensor = sht40.new(&mut bus)
//
// The controller runs a list of up to eight commands (COMD0..COMD7: RSTART,
// WRITE n, READ n, STOP, END) over 32-byte FIFOs. A transaction is one
// list where its bytes fit; a longer one goes in pieces, each ended by an
// END command, which holds SCL low until the next piece starts. The
// controller checks every acknowledge of a byte the master writes; a
// NACK, a timeout or a lost arbitration ends the transaction with
// Err(Nack) and resets the controller's state machine.
//
// The timing is ESP-IDF's for 100 kHz from the 40 MHz crystal (its
// i2c_ll_cal_bus_clk): half a period of 200 cycles, SCL high for 102 of
// them plus a wait of 98 for a slave that stretches it, SDA changed 50
// cycles after SCL falls and sampled 100 after it rises.

use hal.device.{Pin, Pull}
use hal.gpio
use hal.traits.I2cError

// The master, and the next free command of its list.
pub affine struct I2c { k: u8 }

// The commands (op code bits 11..13; ack_value bit 10, the master's
// acknowledge of a byte it reads; ack_check_en bit 8, check the slave's
// against ack_exp bit 9, 0; the byte count bits 0..7).
const RSTART: u32 = 6 << 11
const WRITE: u32 = 1 << 11 | 1 << 8
const READ: u32 = 3 << 11
const NACK: u32 = 1 << 10
const STOP: u32 = 2 << 11
const END: u32 = 4 << 11

// INT_RAW: end_detect, trans_complete; arbitration_lost, time_out, nack.
const DONE_END: u32 = 1 << 3
const DONE_STOP: u32 = 1 << 7
const FAILED: u32 = 1 << 5 | 1 << 8 | 1 << 10

// CTR: sda_force_out, scl_force_out, rx_full_ack_level, arbitration_en
// (the reset's), ms_mode the master; trans_start, fsm_rst and conf_upgate
// are strobes.
const CTR: u32 = 0x20B | 1 << 4

// Half a period of SCL in cycles of the 40 MHz crystal.
const HALF: u32 = 200

// Claims SDA and SCL: the controller clocked and out of reset, its timing,
// both pins open drain through the matrix, each line's input from its pin.
#[claim(sda, scl)]
pub fn i2c(sda: Pin, scl: Pin) -> I2c {
    i2c0_clock()                     // the manifest's: 40 MHz, undivided (the C6's in PCR)
    I2C0_SCL_LOW_PERIOD = HALF - 1
    I2C0_SCL_HIGH_PERIOD = (HALF / 2 - 2) << 9 | (HALF / 2 + 2)
    I2C0_SDA_HOLD = HALF / 4 - 1
    I2C0_SDA_SAMPLE = HALF / 2 - 1
    I2C0_SCL_START_HOLD = HALF - 1
    I2C0_SCL_RSTART_SETUP = HALF - 1
    I2C0_SCL_STOP_HOLD = HALF - 1
    I2C0_SCL_STOP_SETUP = HALF - 1
    I2C0_TO = 1 << 5 | 20            // time_out_en, 2^20 cycles (26 ms) of SCL held
    I2C0_CTR = CTR | 1 << 11         // conf_upgate: the timing takes effect
    line(sda.bit, I2C0_SDA_SIGNAL)   // I2CEXT0_SDA
    line(scl.bit, I2C0_SCL_SIGNAL)   // I2CEXT0_SCL
    i2c0_inputs(sda.bit, scl.bit)
    I2c { k: 0 }
}

// A line's pin: open drain, the controller's signal out, function 1 with
// the input on and pulled up.
fn line(bit: u8, signal: u32) {
    gpio.pad(bit, 1 << 2)
    gpio.out_sel(bit, signal)
    gpio.matrix(bit, Pull.Up)
}

// I2cBus's methods: each is one transaction, complete before it returns
// (async, and it never suspends, docs/async.md §10). Err(Nack) when the
// device does not acknowledge its address or a byte written to it.
pub async fn write(b: &mut I2c, addr: u8, data: &[u8]) -> Result<(), I2cError> {
    begin(b)
    send(b, addr, data)?
    go(b, STOP)
}

pub async fn read(b: &mut I2c, addr: u8, buf: &mut [u8]) -> Result<(), I2cError> {
    begin(b)
    receive(b, addr, buf)
}

// The write, a repeated start, and the read.
pub async fn write_read(b: &mut I2c, addr: u8, data: &[u8], buf: &mut [u8])
    -> Result<(), I2cError> {
    begin(b)
    send(b, addr, data)?
    receive(b, addr, buf)
}

// A new list, with both FIFOs emptied.
fn begin(b: &mut I2c) {
    b.k = 0
    I2C0_FIFO_CONF.rx_fifo_rst = 1
    I2C0_FIFO_CONF.tx_fifo_rst = 1
    I2C0_FIFO_CONF.rx_fifo_rst = 0
    I2C0_FIFO_CONF.tx_fifo_rst = 0
}

// A start and the address byte for a write, then the bytes of data: the
// commands are left in the list for the caller to end, a piece of 31
// bytes at a time (the TX FIFO, with room for a read's address after it).
fn send(b: &mut I2c, addr: u8, data: &[u8]) -> Result<(), I2cError> {
    op(b, RSTART)
    I2C0_DATA = (addr as u32) << 1
    var n: u32 = 1
    var i: u32 = 0
    let len = data.len() as u32
    loop {
        while i < len && n < 31 {
            I2C0_DATA = data[i] as u32
            i += 1
            n += 1
        }
        op(b, WRITE | n)
        if i == len { return Ok(()) }
        go(b, END)?
        n = 0
    }
}

// A (repeated) start and the address byte for a read, then buf's bytes,
// every one acknowledged but the last, and a stop: 32 bytes a piece (the
// RX FIFO).
fn receive(b: &mut I2c, addr: u8, buf: &mut [u8]) -> Result<(), I2cError> {
    op(b, RSTART)
    I2C0_DATA = (addr as u32) << 1 | 1
    op(b, WRITE | 1)
    let len = buf.len() as u32
    if len == 0 { return go(b, STOP) }
    var i: u32 = 0
    loop {
        let n = if len - i > 32 { 32 } else { len - i }
        if i + n == len {
            if n > 1 { op(b, READ | (n - 1)) }
            op(b, READ | NACK | 1)
            go(b, STOP)?
        } else {
            op(b, READ | n)
            go(b, END)?
        }
        var j: u32 = 0
        while j < n {
            buf[i + j] = I2C0_DATA.fifo_rdata as u8
            j += 1
        }
        i += n
        if i == len { return Ok(()) }
    }
}

// Command k of the list.
fn op(b: &mut I2c, v: u32) {
    match b.k {
        0 => { I2C0_COMD0 = v }
        1 => { I2C0_COMD1 = v }
        2 => { I2C0_COMD2 = v }
        3 => { I2C0_COMD3 = v }
        4 => { I2C0_COMD4 = v }
        5 => { I2C0_COMD5 = v }
        6 => { I2C0_COMD6 = v }
        _ => { I2C0_COMD7 = v }
    }
    b.k += 1
}

// The list so far, ended by last (STOP or END), runs; the next list starts
// at COMD0. A NACK, a timeout or a lost arbitration resets the state
// machine and lets the bus go.
fn go(b: &mut I2c, last: u32) -> Result<(), I2cError> {
    op(b, last)
    b.k = 0
    I2C0_INT_CLR = 0x3FFFF
    I2C0_CTR = CTR | 1 << 5          // trans_start
    let done = if last == END { DONE_END } else { DONE_STOP }
    loop {
        let raw = I2C0_INT_RAW as u32
        if raw & FAILED != 0 {
            // after a NACK the master sends its stop by itself: the bus is
            // let go when that is done (trans_complete), within the stop's
            // few microseconds, before the state machine's reset
            var n: u32 = 0
            while raw & NACK != 0 && I2C0_INT_RAW as u32 & DONE_STOP == 0 && n < 1000 { n += 1 }
            I2C0_CTR = CTR | 1 << 10   // fsm_rst
            return Err(I2cError.Nack)
        }
        if raw & done != 0 { return Ok(()) }
    }
}
