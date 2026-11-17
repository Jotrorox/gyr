// The ESP32-C3's facts the blob OS layer needs (docs/blob_osi.md §6;
// hal.arch.riscv.esp_osi is the layer, written once for the C3 and the
// C6). The C3's BLE controller is three archives a project names in
// `[c] archives`, with the mask ROM's symbol files in `[c] symbols`
// (vendor/esp32c3/README.md):
//
//     archives = ["…/vendor/esp32c3/libbtdm_app.a", "…/vendor/esp32c3/libphy.a",
//                 "…/vendor/esp32c3/libbtbb.a", "…/std/hal/arch/riscv/esp_osi/c/libesp_osi.a"]
//     symbols = ["…/vendor/esp32c3/rom/esp32c3.rom.ld", "…/rom/esp32c3.rom.bt_funcs.ld",
//                "…/rom/esp32c3.rom.eco3.ld", "…/rom/esp32c3.rom.eco3_bt_funcs.ld",
//                "…/rom/esp32c3.rom.libgcc.ld", "…/rom/esp32c3.rom.newlib.ld"]

// The factory MAC address in eFuse block 1 (TRM "eFuse Controller":
// EFUSE_RD_MAC_SPI_SYS_0_REG and _1_REG at 0x6000_8800 + 0x44, + 0x48):
// its low 32 bits, and the high 16 in the low half of the second word.
pub reg EFUSE_RD_MAC_SPI_SYS_0 @0x60008844 : u32 access ro
pub reg EFUSE_RD_MAC_SPI_SYS_1 @0x60008848 : u32 access ro

