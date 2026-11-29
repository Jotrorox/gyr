// The Wi-Fi driver's interrupts (docs/wifi.md §3.2): an ISR for each
// source the driver routes, which runs the handler it gave for that
// source's line, while the line is enabled (the C half's esp_wifi_isr).
// Sources by ESP-IDF's soc/interrupts.h: ETS_WIFI_MAC_INTR_SOURCE 0,
// ETS_WIFI_PWR_INTR_SOURCE 2 (the manifest's VECTORS names them,
// VECTORS[1 + n] being source n). hal.arch.riscv.esp_wifi's start() uses
// this module, so a program that only measures the driver's link needs
// no interrupt.
extern "C" {
    #[stack_bound(1024)]
    #[isr_safe]
    fn esp_wifi_isr(source: u32)
}

#[isr(WIFI_MAC)]
fn wifi_mac() { esp_wifi_isr(0) }

#[isr(WIFI_PWR)]
fn wifi_pwr() { esp_wifi_isr(2) }

pub fn bind() {}
