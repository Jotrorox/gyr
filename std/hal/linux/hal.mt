// hal.linux: Hosted Linux HAL over character devices (docs/hosted_hal.md,
// Task 80). Implements Mote's hardware traits (hal.traits.{I2cBus, UartTx,
// UartRx} plus hosted Pin and SpiBus) over /dev/gpiochipN, /dev/spidevX.Y,
// /dev/i2c-N, and /dev/tty*.
//
// Drivers written against bus traits (such as std.drivers.sht40, which
// requires only hal.I2cBus) run unchanged on Linux boards (Raspberry Pi,
// BeagleBone, etc.). Drivers requiring deterministic hardware timing or PIO
// (such as DHT22's `exact-timing` or WS2812's `programs | exact-timing`) are
// refused at compile time by capability checking against HostCaps.

use hal.host.Errno
use hal.linux.gpio
use hal.linux.i2c
use hal.linux.spi
use hal.linux.tty

// Hosted GPIO pin trait matching GpioLine.
pub trait Pin {
    fn set_high(&mut self) -> Result<(), Errno>
    fn set_low(&mut self) -> Result<(), Errno>
    fn set(&mut self, high: bool) -> Result<(), Errno>
    fn is_high(&self) -> Result<bool, Errno>
    fn is_low(&self) -> Result<bool, Errno>
}

// Hosted SPI bus trait matching SpiDev.
pub trait SpiBus {
    async fn transfer(&mut self, tx: &[u8], rx: &mut [u8]) -> Result<usize, Errno>
    async fn write(&mut self, tx: &[u8]) -> Result<(), Errno>
    async fn read(&mut self, rx: &mut [u8]) -> Result<(), Errno>
}

// Re-exported device types and configuration structs.
pub type GpioLine = gpio.GpioLine
pub type GpioBias = gpio.GpioBias
pub type GpioDir = gpio.GpioDir
pub type EdgeKind = gpio.EdgeKind
pub type EdgeEvent = gpio.EdgeEvent

pub type SpiDev = spi.SpiDev
pub type SpiMode = spi.SpiMode
pub type SpiTransfer = spi.SpiTransfer

pub type I2cDev = i2c.I2cDev
pub type I2cMsg = i2c.I2cMsg
pub type I2cRdwrData = i2c.I2cRdwrData

pub type TtyUart = tty.TtyUart
pub type TtyTx = tty.TtyTx
pub type TtyRx = tty.TtyRx
pub type Termios = tty.Termios

// Convenience constructors for Linux character devices.
pub fn open_gpio_output(chip_path: Str, offset: u32, initial_high: bool) -> Result<GpioLine, Errno> {
    gpio.open_output(chip_path, offset, initial_high)
}

pub fn open_gpio_input(
    chip_path: Str,
    offset: u32,
    bias: GpioBias,
    edge: EdgeKind,
) -> Result<GpioLine, Errno> {
    gpio.open_input(chip_path, offset, bias, edge)
}

pub fn open_spi(path: Str, mode: SpiMode, speed_hz: u32) -> Result<SpiDev, Errno> {
    spi.open(path, mode, speed_hz)
}

pub fn open_i2c(bus_path: Str) -> Result<I2cDev, Errno> {
    i2c.open(bus_path)
}

pub fn open_tty(path: Str, baud: u32) -> Result<TtyUart, Errno> {
    tty.open(path, baud)
}
