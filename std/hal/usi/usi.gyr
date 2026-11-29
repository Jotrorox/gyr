// The Universal Serial Interface (USI) of an AVR, the ATtiny85's, as an
// I2C master in standard mode (doc.pdf: hal/devices/attiny85 holds "gpio,
// usi, timers for this part, implementing hal.traits"). I2c implements
// hal.traits.I2cBus, so a driver written against the trait
// (std/drivers/sht40) runs on it:
//
//     var bus = usi.i2c(PB0, PB2)
//     var sensor = sht40.new(&mut bus)
//
// The pins are the USI's, SDA then SCL (the ATtiny85's PB0 and PB2; the
// manifest's USI table says which, and the compiler checks the call
// against it). The rate is standard mode's, at most 100 kHz (RATE): every
// phase of the clock lasts at least half its period, 5 us, counted in
// cycles of the configured clock, so the bus meets standard mode's
// minimum times (t_LOW 4.7 us, t_HIGH 4.0 us, the start, stop and
// bus-free times) at any clock; the code between the waits only adds to
// them (docs/drivers.md §2). The lines need pull-up resistors (an SHT40
// breakout has them): in two-wire mode the USI drives them low or lets
// them go, and the part's own pull-ups are off.

use hal.device.Pin
use hal.devices.attiny85.{DDRB, PINB, PORTB, USI, USICR, USIDR, USISR}
use hal.traits.I2cError

// The bus's clock rate: standard mode's, the only one in Phase 1.
pub const RATE: Frequency = 100.khz()

// The bus, which owns the two pins for the whole program.
pub affine struct I2c { on: bool }

const SDA: u8 = 1 << (USI.sda.bit & 7)
const SCL: u8 = 1 << (USI.scl.bit & 7)

// USICR: two-wire mode (usiwm 2), the shift register clocked by SCL's
// rising edge (usics 2), the counter by the USITC strobe (usiclk); TICK
// adds the strobe, which toggles SCL and counts one edge.
const CR: u8 = 0x2A
const TICK: u8 = 0x2B

// USISR: every flag cleared and the counter at 0 (sixteen edges, a byte)
// or at 14 (two edges, the acknowledge's bit).
const BYTE: u8 = 0xF0
const BIT: u8 = 0xFE

// Claims SDA and SCL and lets both lines go high: the USI in two-wire
// mode, both pins open-drain outputs, the shift register all ones.
#[claim(sda, scl)]
pub fn i2c(sda: Pin, scl: Pin) -> I2c {
    PORTB = PORTB | SDA | SCL
    DDRB = DDRB | SDA | SCL
    USIDR = 0xFF
    USICR = CR
    USISR = BYTE
    I2c { on: true }
}

// I2cBus's methods: each is one transaction, complete before it returns
// (async, and it never suspends, docs/async.md §10). Err(Nack) when the
// device does not acknowledge its address or a byte written to it.
pub async fn write(b: &mut I2c, addr: u8, data: &[u8]) -> Result<(), I2cError> {
    let none: [u8; 0] = []
    var buf = none
    run(addr, data, &mut buf)
}

pub async fn read(b: &mut I2c, addr: u8, buf: &mut [u8]) -> Result<(), I2cError> {
    let none: [u8; 0] = []
    run(addr, &none, buf)
}

// The write, a repeated start, and the read.
pub async fn write_read(b: &mut I2c, addr: u8, data: &[u8], buf: &mut [u8])
    -> Result<(), I2cError> {
    run(addr, data, buf)
}

// A transaction: a start and the write of data (when there is some, or
// nothing to read), then a (repeated) start and the read of buf, every
// byte but the last acknowledged; a stop. Err(Nack) at the first byte
// the device does not acknowledge.
fn run(addr: u8, data: &[u8], buf: &mut [u8]) -> Result<(), I2cError> {
    var ok = true
    if data.len() > 0 || buf.len() == 0 {
        ok = put(addr << 1, data)
    }
    if ok && buf.len() > 0 {
        ok = put(addr << 1 | 1, &[])
        for i in 0..buf.len() {
            if ok {
                buf[i] = recv(i + 1 == buf.len())
            }
        }
    }
    stop()
    if ok { Ok(()) } else { Err(I2cError.Nack) }
}

// A start, the address byte a and the bytes of data, until one is not
// acknowledged; whether all were.
fn put(a: u8, data: &[u8]) -> bool {
    start()
    var ok = send(a)
    for x in data {
        if ok {
            ok = send(x)
        }
    }
    ok
}

// Half a clock period at RATE.
fn half() { 5.us().spin() }

// Waits while a device stretches the clock, for at most 255 reads of the
// pin: a line nothing pulls up reads low, and the transaction goes on (its
// acknowledge then fails or its data is wrong) rather than hang.
fn scl_high() {
    var n: u8 = 255
    while PINB & SCL == 0 && n != 0 {
        n -%= 1
    }
}

// A start, or a repeated start with SCL low: SCL let go, then SDA low
// while SCL is high, then SCL low and SDA back to the shift register's
// bit 7. SCL is an input while SDA falls: the USI's start detector holds
// SCL low while its output is on, which would cut t_HD;STA short.
fn start() {
    PORTB = PORTB | SCL
    scl_high()
    DDRB = DDRB & ~SCL
    half()
    PORTB = PORTB & ~SDA
    half()
    PORTB = PORTB & ~SCL
    DDRB = DDRB | SCL
    PORTB = PORTB | SDA
}

// A stop: SDA low while SCL is low, SCL let go, then SDA let go while SCL
// is high, and the bus-free time after it.
fn stop() {
    PORTB = PORTB & ~SDA
    half()
    PORTB = PORTB | SCL
    scl_high()
    half()
    PORTB = PORTB | SDA
    half()
}

// Clocks the counter to its overflow from sr: the shift register sends
// its bits on SDA and takes in what SDA reads at each rising edge. Then
// SDA is let go again (all ones, an output) and the byte read returned.
fn transfer(sr: u8) -> u8 {
    USISR = sr
    loop {
        half()
        USICR = TICK
        scl_high()
        half()
        USICR = TICK
        if USISR.usioif == 1 {
            break
        }
    }
    half()
    let v = USIDR as u8
    USIDR = 0xFF
    DDRB = DDRB | SDA
    v
}

// Sends v; whether the device acknowledged it (held SDA low on the ninth
// clock).
fn send(v: u8) -> bool {
    USIDR = v
    transfer(BYTE)
    DDRB = DDRB & ~SDA
    transfer(BIT) & 1 == 0
}

// Reads a byte and acknowledges it, or not when it is the last.
fn recv(last: bool) -> u8 {
    DDRB = DDRB & ~SDA
    let v = transfer(BYTE)
    USIDR = if last { 0xFF } else { 0x00 }
    transfer(BIT)
    v
}
