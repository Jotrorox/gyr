// mote: test
// What the ESP32-C3's AES model refuses (docs/sim_esp.md §13): each test
// is a run of its own and ends at its simulator error. The block touched
// while held in reset, AES-256, the DMA mode (TRIGGER with DMA_ENABLE,
// and CONTINUE), a byte order other than the reset's, a load of TEXT_OUT
// or a store while it is busy, and an offset with no register.

reg AES_NONE @0x6003A0BC : u32

fn aes_on() {
    SYSTEM_PERIP_CLK_EN1.crypto_aes_clk_en = 1
    SYSTEM_PERIP_RST_EN1.crypto_aes_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_ds_rst = 0
}

#[test]
// error@+1: test aes_held: the simulator stopped with an error
fn aes_held() {
    SYSTEM_PERIP_CLK_EN1.crypto_aes_clk_en = 1
    AES_MODE = 0
}

#[test]
// error@+1: test aes256: the simulator stopped with an error
fn aes256() {
    aes_on()
    AES_MODE = 2
    AES_TRIGGER = 1
}

#[test]
// error@+1: test aes_dma: the simulator stopped with an error
fn aes_dma() {
    aes_on()
    AES_DMA_ENABLE = 1
    AES_TRIGGER = 1
}

#[test]
// error@+1: test aes_continue: the simulator stopped with an error
fn aes_continue() {
    aes_on()
    AES_CONTINUE = 1
}

#[test]
// error@+1: test aes_endian: the simulator stopped with an error
fn aes_endian() {
    aes_on()
    AES_ENDIAN = 0x3F
    AES_TRIGGER = 1
}

#[test]
// error@+1: test aes_load_while_busy: the simulator stopped with an error
fn aes_load_while_busy() {
    aes_on()
    AES_TRIGGER = 1
    assert(AES_TEXT_OUT_0 as u32 != 1)
}

#[test]
// error@+1: test aes_store_while_busy: the simulator stopped with an error
fn aes_store_while_busy() {
    aes_on()
    AES_TRIGGER = 1
    AES_KEY_0 = 1
}

#[test]
// error@+1: test aes_load_no_register: the simulator stopped with an error
fn aes_load_no_register() {
    aes_on()
    assert(AES_NONE as u32 != 1)
}

#[test]
// error@+1: test aes_store_no_register: the simulator stopped with an error
fn aes_store_no_register() {
    aes_on()
    AES_NONE = 1
}
