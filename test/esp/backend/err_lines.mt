// mote: build --std ../../../std --target esp32c3 -o /dev/null
// More bound sources than CPU lines (docs/rv32.md §4.1): each source the
// program binds takes a line of its own, and the ESP32-C3 has 31.

fn main() -> never {
    loop {}
}

#[isr(WIFI_MAC)]
fn h0() {}

#[isr(WIFI_MAC_NMI)]
fn h1() {}

#[isr(WIFI_PWR)]
fn h2() {}

#[isr(WIFI_BB)]
fn h3() {}

#[isr(BT_MAC)]
fn h4() {}

#[isr(BT_BB)]
fn h5() {}

#[isr(BT_BB_NMI)]
fn h6() {}

#[isr(RWBT)]
fn h7() {}

#[isr(RWBLE)]
fn h8() {}

#[isr(RWBT_NMI)]
fn h9() {}

#[isr(RWBLE_NMI)]
fn h10() {}

#[isr(I2C_MASTER)]
fn h11() {}

#[isr(SLC0)]
fn h12() {}

#[isr(SLC1)]
fn h13() {}

#[isr(APB_CTRL)]
fn h14() {}

#[isr(UHCI0)]
fn h15() {}

#[isr(GPIO)]
fn h16() {}

#[isr(GPIO_NMI)]
fn h17() {}

#[isr(SPI1)]
fn h18() {}

#[isr(SPI2)]
fn h19() {}

#[isr(I2S1)]
fn h20() {}

#[isr(UART0)]
fn h21() {}

#[isr(UART1)]
fn h22() {}

#[isr(LEDC)]
fn h23() {}

#[isr(EFUSE)]
fn h24() {}

#[isr(TWAI)]
fn h25() {}

#[isr(USB_SERIAL_JTAG)]
fn h26() {}

#[isr(RTC_CORE)]
fn h27() {}

#[isr(RMT)]
fn h28() {}

#[isr(I2C_EXT0)]
fn h29() {}

#[isr(TIMER1_INTR)]
fn h30() {}

#[isr(TIMER2_INTR)]
// error@+1: #[isr(TIMER2_INTR)]: the program binds more interrupt sources than the esp32c3 has CPU lines (RISCV.lines = 31), and each bound source takes a line of its own
fn h31() {}
