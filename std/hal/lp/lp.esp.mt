// The ESP32-C6's LP peripherals for a program on its LP core (docs/cores.md
// §11; doc.pdf's `lp.i2c0.configure(…, sda = LP_GPIO6, scl = LP_GPIO7)`):
// the LP I2C master behind hal.traits.I2cBus. Its lines are fixed, LP_GPIO6
// SDA and LP_GPIO7 SCL (GPIO6 and GPIO7, given to the LP side by
// LP_AON_GPIO_MUX and their LP IO function 1), open drain with the pads'
// pull-ups; the timing is i2c.esp.mt's for 100 kHz, from the 20 MHz of
// XTAL_D2 (LP_CLKRST_LPPERI's lp_i2c_clk_sel 1):
//
//     var bus = lp.i2c(GPIO6, GPIO7)
//     var sensor = sht40.new(&mut bus)
//
// The controller is I2C0's (docs/manifest.md §24.6) with 16-byte FIFOs: a
// transaction is one command list and at most 15 bytes each way; a longer
// one, a NACK, a timeout or a lost arbitration is Err(Nack). The LP timer
// is the LP core's tick, so its timer.after is hal.timer's.

use hal.device.Pin
use hal.traits.I2cError

pub affine struct I2c { k: u8 }

// The commands and flags of i2c.esp.mt.
const RSTART: u32 = 6 << 11
const WRITE: u32 = 1 << 11 | 1 << 8
const READ: u32 = 3 << 11
const NACK: u32 = 1 << 10
const STOP: u32 = 2 << 11
const DONE: u32 = 1 << 7
const FAILED: u32 = 1 << 5 | 1 << 8 | 1 << 10
// CTR: sda_force_out, scl_force_out, rx_full_ack_level, arbitration_en;
// the LP controller is a master alone (no ms_mode)
const CTR: u32 = 0x20B
const FIFO: u32 = 15

// Half a period of SCL in cycles of XTAL_D2's 20 MHz.
const HALF: u32 = 100

// Claims SDA (LP_GPIO6) and SCL (LP_GPIO7): the controller's clock and
// timing, both pads given to the LP side, function 1, input on, pulled up,
// open drain.
#[claim(sda, scl)]
pub fn i2c(sda: Pin, scl: Pin) -> I2c {
    assert(sda.bit == 6 && scl.bit == 7)
    LP_CLKRST_LPPERI.lp_i2c_clk_sel = 1
    LP_AON_GPIO_MUX.sel = LP_AON_GPIO_MUX.sel | 0xC0
    LP_IO_GPIO6 = 1 << 12 | 1 << 9 | 1 << 8 | 1 << 4 | 1 << 3   // mcu_sel 1, fun_ie, fun_wpu, mcu_ie, mcu_wpu
    LP_IO_GPIO7 = 1 << 12 | 1 << 9 | 1 << 8 | 1 << 4 | 1 << 3
    LP_IO_PIN6.pad_driver = 1
    LP_IO_PIN7.pad_driver = 1
    LP_IO_LPI2C = 3 << 30                                       // the lines' inputs on
    LP_I2C0_I2C_SCL_LOW_PERIOD = HALF - 1
    LP_I2C0_I2C_SCL_HIGH_PERIOD = (HALF / 2 - 2) << 9 | (HALF / 2 + 2)
    LP_I2C0_I2C_SDA_HOLD = HALF / 4 - 1
    LP_I2C0_I2C_SDA_SAMPLE = HALF / 2 - 1
    LP_I2C0_I2C_SCL_START_HOLD = HALF - 1
    LP_I2C0_I2C_SCL_RSTART_SETUP = HALF - 1
    LP_I2C0_I2C_SCL_STOP_HOLD = HALF - 1
    LP_I2C0_I2C_SCL_STOP_SETUP = HALF - 1
    LP_I2C0_I2C_TO = 1 << 5 | 20
    LP_I2C0_I2C_CTR = CTR | 1 << 11
    I2c { k: 0 }
}

// I2cBus's methods, each one transaction, complete before it returns.
pub async fn write(b: &mut I2c, addr: u8, data: &[u8]) -> Result<(), I2cError> {
    begin(b)
    send(b, addr, data)?
    go(b)
}

pub async fn read(b: &mut I2c, addr: u8, buf: &mut [u8]) -> Result<(), I2cError> {
    begin(b)
    receive(b, addr, buf)
}

pub async fn write_read(b: &mut I2c, addr: u8, data: &[u8], buf: &mut [u8])
    -> Result<(), I2cError> {
    begin(b)
    send(b, addr, data)?
    receive(b, addr, buf)
}

fn begin(b: &mut I2c) {
    b.k = 0
    LP_I2C0_FIFO_CONF.rx_fifo_rst = 1
    LP_I2C0_FIFO_CONF.tx_fifo_rst = 1
    LP_I2C0_FIFO_CONF.rx_fifo_rst = 0
    LP_I2C0_FIFO_CONF.tx_fifo_rst = 0
}

// A start, the address for a write and the bytes, the list left open.
fn send(b: &mut I2c, addr: u8, data: &[u8]) -> Result<(), I2cError> {
    let len = data.len() as u32
    if len > FIFO - 1 { return Err(I2cError.Nack) }
    op(b, RSTART)
    LP_I2C0_I2C_DATA = (addr as u32) << 1
    var i: u32 = 0
    while i < len {
        LP_I2C0_I2C_DATA = data[i] as u32
        i += 1
    }
    op(b, WRITE | (len + 1))
    Ok(())
}

// A (repeated) start, the address for a read, buf's bytes (the last one
// not acknowledged) and a stop.
fn receive(b: &mut I2c, addr: u8, buf: &mut [u8]) -> Result<(), I2cError> {
    let len = buf.len() as u32
    if len > FIFO { return Err(I2cError.Nack) }
    op(b, RSTART)
    LP_I2C0_I2C_DATA = (addr as u32) << 1 | 1
    op(b, WRITE | 1)
    if len > 1 { op(b, READ | (len - 1)) }
    if len > 0 { op(b, READ | NACK | 1) }
    go(b)?
    var j: u32 = 0
    while j < len {
        buf[j] = LP_I2C0_I2C_DATA as u8
        j += 1
    }
    Ok(())
}

fn op(b: &mut I2c, v: u32) {
    match b.k {
        0 => { LP_I2C0_I2C_COMD0 = v }
        1 => { LP_I2C0_I2C_COMD1 = v }
        2 => { LP_I2C0_I2C_COMD2 = v }
        3 => { LP_I2C0_I2C_COMD3 = v }
        4 => { LP_I2C0_I2C_COMD4 = v }
        5 => { LP_I2C0_I2C_COMD5 = v }
        6 => { LP_I2C0_I2C_COMD6 = v }
        _ => { LP_I2C0_I2C_COMD7 = v }
    }
    b.k += 1
}

// The list, ended by a stop, runs; a NACK, a timeout or a lost arbitration
// resets the state machine once the master's own stop is done.
fn go(b: &mut I2c) -> Result<(), I2cError> {
    op(b, STOP)
    b.k = 0
    LP_I2C0_I2C_INT_CLR = 0xFFFF
    LP_I2C0_I2C_CTR = CTR | 1 << 5
    loop {
        let raw = LP_I2C0_I2C_INT_RAW as u32
        if raw & FAILED != 0 {
            var n: u32 = 0
            while raw & NACK != 0 && LP_I2C0_I2C_INT_RAW as u32 & DONE == 0 && n < 1000 { n += 1 }
            LP_I2C0_I2C_CTR = CTR | 1 << 10
            return Err(I2cError.Nack)
        }
        if raw & DONE != 0 { return Ok(()) }
    }
}

// ---- the LP pins as outputs (LP_GPIO0..LP_GPIO7, GPIO0..GPIO7) ----------------

// An LP pin driven by the LP core: given to the LP side
// (LP_AON_GPIO_MUX), its LP IO function the GPIO (0), its output on.
pub affine struct Out { bit: u8 }

#[claim(pin)]
pub fn output(pin: Pin) -> Out {
    assert(pin.bit < 8)
    let m = 1 << (pin.bit as u32)
    LP_AON_GPIO_MUX.sel = LP_AON_GPIO_MUX.sel | m
    LP_IO_OUT_DATA_W1TC = m
    LP_IO_OUT_ENABLE_W1TS = m
    Out { bit: pin.bit }
}

pub fn set_high(o: &Out) { LP_IO_OUT_DATA_W1TS = 1 << (o.bit as u32) }
pub fn set_low(o: &Out) { LP_IO_OUT_DATA_W1TC = 1 << (o.bit as u32) }

pub fn toggle(o: &Out) {
    let m = 1 << (o.bit as u32)
    if LP_IO_OUT_DATA.out_data as u32 & m != 0 { LP_IO_OUT_DATA_W1TC = m } else { LP_IO_OUT_DATA_W1TS = m }
}
