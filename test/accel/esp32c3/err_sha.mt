// mote: test
// What the ESP32-C3's SHA model refuses (docs/sim_esp.md §13): each test
// is a run of its own and ends at its simulator error. The block touched
// while unclocked, or held in reset by the HMAC's reset (SHA needs the
// digital signature's and the HMAC's clear as well as its own), a store
// or a load of H_MEM while it is busy, the DMA mode, SHA-1, and an offset
// with no register, loaded and stored. START and the access that must
// find the block busy run from SRAM (#[ram]), so that no XIP miss of the
// flash cache (168 cycles) comes between them and outlasts the block's
// 80 cycles, wherever the code lands.

reg SHA_NONE @0x6003B030 : u32

fn sha_on() {
    SYSTEM_PERIP_CLK_EN1.crypto_sha_clk_en = 1
    SYSTEM_PERIP_RST_EN1.crypto_sha_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_hmac_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_ds_rst = 0
}

#[test]
// error@+1: test sha_unclocked: the simulator stopped with an error
fn sha_unclocked() { SHA_MODE = 2 }

#[test]
// error@+1: test sha_held_by_hmac: the simulator stopped with an error
fn sha_held_by_hmac() {
    SYSTEM_PERIP_CLK_EN1.crypto_sha_clk_en = 1
    SYSTEM_PERIP_RST_EN1.crypto_sha_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_ds_rst = 0
    SHA_MODE = 2
}

#[ram]
fn start_then_store() {
    SHA_START = 1
    SHA_M_MEM0 = 0
}

#[ram]
fn start_then_load() -> u32 {
    SHA_START = 1
    SHA_H_MEM0 as u32
}

#[test]
// error@+1: test sha_store_while_busy: the simulator stopped with an error
fn sha_store_while_busy() {
    sha_on()
    SHA_MODE = 2
    start_then_store()
}

#[test]
// error@+1: test sha_load_while_busy: the simulator stopped with an error
fn sha_load_while_busy() {
    sha_on()
    SHA_MODE = 2
    assert(start_then_load() != 1)
}

#[test]
// error@+1: test sha_dma: the simulator stopped with an error
fn sha_dma() {
    sha_on()
    SHA_DMA_START = 1
}

#[test]
// error@+1: test sha1: the simulator stopped with an error
fn sha1() {
    sha_on()
    SHA_MODE = 0
    SHA_START = 1
}

#[test]
// error@+1: test sha_load_no_register: the simulator stopped with an error
fn sha_load_no_register() {
    sha_on()
    assert(SHA_NONE as u32 != 1)
}

#[test]
// error@+1: test sha_store_no_register: the simulator stopped with an error
fn sha_store_no_register() {
    sha_on()
    SHA_NONE = 1
}
