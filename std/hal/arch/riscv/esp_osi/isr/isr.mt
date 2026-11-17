// The BLE controller's interrupts (docs/blob_osi.md §4.3): an ISR for each
// source the controller allocates, which runs the handler it gave for
// that source (hal.arch.riscv.esp_osi's interrupt). Sources by ESP-IDF's
// soc/interrupts.h: ETS_BT_MAC_INTR_SOURCE 4, ETS_BT_BB_INTR_SOURCE 5,
// ETS_RWBT_INTR_SOURCE 7, ETS_RWBLE_INTR_SOURCE 8 (the manifest's VECTORS
// names them, VECTORS[1 + n] being source n). hal.arch.riscv.esp_ble uses
// this module; on the ESP32-C3 the backend binds these ISRs once it routes
// the interrupt matrix (Phase 3 task 56b).
use hal.arch.riscv.esp_osi as osi

#[isr(BT_MAC)]
fn osi_bt_mac() { osi.interrupt(4) }

#[isr(BT_BB)]
fn osi_bt_bb() { osi.interrupt(5) }

#[isr(RWBT)]
fn osi_rwbt() { osi.interrupt(7) }

#[isr(RWBLE)]
fn osi_rwble() { osi.interrupt(8) }

// Called by hal.arch.riscv.esp_ble's start(): a module is part of a
// program when the program names something of it, and these ISRs are
// what that brings in.
pub fn bind() {}
