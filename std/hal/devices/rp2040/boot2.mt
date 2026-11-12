// The RP2040's second-stage loaders (docs/manifest.md §16.6, docs/thumb.md
// §14): 256 bytes at the start of flash that the boot ROM copies to SRAM
// at 0x20041F00, checks (the CRC-32 in their last four bytes) and calls,
// to set up the flash for execute-in-place before the program runs. Each
// is assembled at compile time by hal.thumb, its CRC computed here, and
// BOOT2 in manifest.mt lists them; [target] boot2 picks one, the first by
// default, and the Thumb backend puts its bytes in front of the vector
// table.
//
// The sequences are the pico-sdk's (src/rp2040/boot_stage2/,
// boot2_w25q080.S and boot2_generic_03h.S with exit_from_boot2.S,
// wait_ssi_ready.S and read_flash_sreg.S, BSD-3-Clause), instruction for
// instruction. Called with lr = 0 (from the boot ROM) they enter the
// program through its vector table at 0x10000100: VTOR, then the MSP and
// the reset vector from the table; called with a return address they
// return to it. r3 holds XIP_SSI's base throughout.

use hal.thumb

// XIP_SSI's registers as offsets from its base (regs.mt's XIP_SSI_*).
const SSI_BASE: u32 = 0x18000000
const SSI_CTRLR0: u32 = 0x00
const SSI_CTRLR1: u32 = 0x04
const SSI_SSIENR: u32 = 0x08
const SSI_BAUDR: u32 = 0x14
const SSI_SR: u32 = 0x28
const SSI_DR0: u32 = 0x60
const SSI_RX_SAMPLE_DLY: u32 = 0xF0
const SSI_SPI_CTRLR0: u32 = 0xF4
const SR_BUSY: u32 = 0x01
const SR_TFE: u32 = 0x04

// PADS_QSPI (datasheet §2.19.6.4): the QSPI pins' pads.
const PADS_QSPI_BASE: u32 = 0x40020000
const PADS_SCLK: u32 = 0x04
const PADS_SD0: u32 = 0x08
const PADS_SD1: u32 = 0x0C
const PADS_SD2: u32 = 0x10
const PADS_SD3: u32 = 0x14
const PAD_SCLK_8MA_FAST: u32 = 2 << 4 | 1   // drive 8 mA, slew fast
const PAD_SCHMITT: u32 = 0x02

// The core's VTOR, and where the program's vector table is.
const VTOR_ADDR: u32 = 0xE000ED08
const VECTOR_TABLE: u32 = 0x10000100

// The flash's commands (the W25Q family's, which most QSPI flash shares).
const CMD_WRITE_ENABLE: u32 = 0x06
const CMD_READ_STATUS: u32 = 0x05
const CMD_READ_STATUS2: u32 = 0x35
const CMD_WRITE_STATUS: u32 = 0x01
const SREG2_QE: u32 = 0x02          // status register 2: quad enable
const CMD_READ_QUAD_IO: u32 = 0xEB  // fast read quad I/O
const CMD_READ_03H: u32 = 0x03          // read, serial: every flash has it
const MODE_CONTINUOUS: u32 = 0xA0   // mode bits M5-4 = 10: the next read needs no command

// CTRLR0: spi_frf (21) standard 0 / quad 2, dfs_32 (16) bits - 1, tmod (8)
// 0 transmit and receive, 3 EEPROM read.
const CTRLR0_TXRX_8: u32 = 7 << 16
const CTRLR0_XIP_QUAD: u32 = 2 << 21 | 31 << 16 | 3 << 8
const CTRLR0_XIP_STD: u32 = 31 << 16 | 3 << 8

// SPI_CTRLR0: xip_cmd (24), wait_cycles (11), inst_l (8) none 0 / 8 bits
// 2, addr_l (2) in nibbles, trans_type (0) 1C1A 0 / 1C2A 1 / 2C2A 2.
const SPI_ENTER_QUAD: u32 = 4 << 11 | 2 << 8 | 8 << 2 | 1
const SPI_XIP_QUAD: u32 = MODE_CONTINUOUS << 24 | 4 << 11 | 8 << 2 | 2
const SPI_XIP_03H: u32 = CMD_READ_03H << 24 | 2 << 8 | 6 << 2

// The CRC-32 the boot ROM checks: polynomial 0x04C11DB7, from 0xFFFFFFFF,
// most significant bit first, no reflection, no final XOR (CRC-32/MPEG-2).
#[comptime]
pub fn crc32(data: &[u8]) -> u32 {
    var crc: u32 = 0xFFFF_FFFF
    for b in data {
        crc = crc ^ (b as u32) << 24
        for _ in 0..8 {
            if crc & 0x8000_0000 != 0 {
                crc = (crc << 1) ^ 0x04C1_1DB7
            } else {
                crc = crc << 1
            }
        }
    }
    crc
}

// A loader's 256 bytes, and how many of them at the start are instructions
// (the listing's; the rest is the literal pool, zeros and the CRC).
struct Boot2Image {
    bytes: [u8; 256],
    code: u32,
}

// The 256 bytes: the code and its pool, zeros to 252, the CRC-32 of those
// 252 bytes little-endian.
#[comptime]
fn image(a: &thumb.Asm) -> Boot2Image {
    let code = thumb.assemble(a)
    assert(code.len() <= 252)
    var out: [u8; 256] = [0; 256]
    for i in 0..code.len() {
        out[i] = code[i]
    }
    var head: [u8; 252] = [0; 252]
    for i in 0..252 {
        head[i] = out[i]
    }
    let crc = crc32(&head)
    out[252] = (crc & 0xFF) as u8
    out[253] = (crc >> 8 & 0xFF) as u8
    out[254] = (crc >> 16 & 0xFF) as u8
    out[255] = (crc >> 24) as u8
    Boot2Image { bytes: out, code: (a.code.len() * 2) as u32 }
}

// exit_from_boot2.S: back to a caller, or into the program.
#[comptime]
fn exit(a: &mut thumb.Asm) {
    let into = thumb.label(a)
    thumb.pop(a, 1 << thumb.R0, false)
    thumb.cmp_i(a, thumb.R0, 0)
    thumb.b(a, thumb.EQ, into)
    thumb.bx(a, thumb.R0)
    thumb.here(a, into)
    thumb.ldr_lit(a, thumb.R0, VECTOR_TABLE)
    thumb.ldr_lit(a, thumb.R1, VTOR_ADDR)
    thumb.str(a, thumb.R0, thumb.R1, 0)
    thumb.ldm(a, thumb.R0, 1 << thumb.R0 | 1 << thumb.R1)
    thumb.msr_msp(a, thumb.R0)
    thumb.bx(a, thumb.R1)
}

// wait_ssi_ready.S: until the TX FIFO is empty and the SSI not busy.
#[comptime]
fn wait_ssi_ready(a: &mut thumb.Asm, l: u8) {
    thumb.here(a, l)
    thumb.push(a, 1 << thumb.R0 | 1 << thumb.R1, true)
    let poll = thumb.label(a)
    thumb.here(a, poll)
    thumb.ldr(a, thumb.R1, thumb.R3, SSI_SR)
    thumb.movs(a, thumb.R0, SR_TFE)
    thumb.tst(a, thumb.R1, thumb.R0)
    thumb.b(a, thumb.EQ, poll)
    thumb.movs(a, thumb.R0, SR_BUSY)
    thumb.tst(a, thumb.R1, thumb.R0)
    thumb.b(a, thumb.NE, poll)
    thumb.pop(a, 1 << thumb.R0 | 1 << thumb.R1, true)
}

// read_flash_sreg.S: the status register whose read command is in r0,
// into r0.
#[comptime]
fn read_flash_sreg(a: &mut thumb.Asm, l: u8, wait: u8) {
    thumb.here(a, l)
    thumb.push(a, 1 << thumb.R1, true)
    thumb.str(a, thumb.R0, thumb.R3, SSI_DR0)
    thumb.str(a, thumb.R0, thumb.R3, SSI_DR0)   // the dummy byte that clocks the answer in
    thumb.bl(a, wait)
    thumb.ldr(a, thumb.R0, thumb.R3, SSI_DR0)   // the byte sent with the command
    thumb.ldr(a, thumb.R0, thumb.R3, SSI_DR0)   // the register
    thumb.pop(a, 1 << thumb.R1, true)
}

// boot2_w25q080.S (the Pico's flash, and the W25Q family's): the pads
// tuned, SCK at clk_sys / 2, quad mode enabled in status register 2 when
// it is not, a dummy 0xEB read with mode bits 0xA0 that leaves the flash
// in continuous-read mode, then XIP reads as quad I/O without a command.
#[comptime]
fn w25q080() -> Boot2Image {
    var a = thumb.new()
    let wait = thumb.label(&mut a)
    let sreg = thumb.label(&mut a)
    let skip = thumb.label(&mut a)
    let busy = thumb.label(&mut a)
    thumb.push(&mut a, 0, true)
    thumb.ldr_lit(&mut a, thumb.R3, PADS_QSPI_BASE)
    thumb.movs(&mut a, thumb.R0, PAD_SCLK_8MA_FAST)
    thumb.str(&mut a, thumb.R0, thumb.R3, PADS_SCLK)
    thumb.ldr(&mut a, thumb.R0, thumb.R3, PADS_SD0)
    thumb.movs(&mut a, thumb.R1, PAD_SCHMITT)
    thumb.bics(&mut a, thumb.R0, thumb.R1)
    thumb.str(&mut a, thumb.R0, thumb.R3, PADS_SD0)
    thumb.str(&mut a, thumb.R0, thumb.R3, PADS_SD1)
    thumb.str(&mut a, thumb.R0, thumb.R3, PADS_SD2)
    thumb.str(&mut a, thumb.R0, thumb.R3, PADS_SD3)
    thumb.ldr_lit(&mut a, thumb.R3, SSI_BASE)
    thumb.movs(&mut a, thumb.R1, 0)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_SSIENR)       // disabled, to configure it
    thumb.movs(&mut a, thumb.R1, 2)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_BAUDR)        // SCK = clk_sys / 2
    thumb.movs(&mut a, thumb.R1, 1)
    thumb.movs(&mut a, thumb.R2, SSI_RX_SAMPLE_DLY)
    thumb.str_r(&mut a, thumb.R1, thumb.R3, thumb.R2)       // sample a cycle late
    // status register 2: QE set, or set it
    thumb.ldr_lit(&mut a, thumb.R1, CTRLR0_TXRX_8)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_CTRLR0)
    thumb.movs(&mut a, thumb.R1, 1)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_SSIENR)
    thumb.movs(&mut a, thumb.R0, CMD_READ_STATUS2)
    thumb.bl(&mut a, sreg)
    thumb.movs(&mut a, thumb.R2, SREG2_QE)
    thumb.cmp(&mut a, thumb.R0, thumb.R2)
    thumb.b(&mut a, thumb.EQ, skip)
    thumb.movs(&mut a, thumb.R1, CMD_WRITE_ENABLE)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_DR0)
    thumb.bl(&mut a, wait)
    thumb.ldr(&mut a, thumb.R1, thumb.R3, SSI_DR0)
    thumb.movs(&mut a, thumb.R1, CMD_WRITE_STATUS)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_DR0)
    thumb.movs(&mut a, thumb.R0, 0)
    thumb.str(&mut a, thumb.R0, thumb.R3, SSI_DR0)          // status register 1: 0
    thumb.str(&mut a, thumb.R2, thumb.R3, SSI_DR0)          // status register 2: QE
    thumb.bl(&mut a, wait)
    thumb.ldr(&mut a, thumb.R1, thumb.R3, SSI_DR0)
    thumb.ldr(&mut a, thumb.R1, thumb.R3, SSI_DR0)
    thumb.ldr(&mut a, thumb.R1, thumb.R3, SSI_DR0)
    thumb.here(&mut a, busy)                                // until the write is done
    thumb.movs(&mut a, thumb.R0, CMD_READ_STATUS)
    thumb.bl(&mut a, sreg)
    thumb.movs(&mut a, thumb.R1, 1)
    thumb.tst(&mut a, thumb.R0, thumb.R1)
    thumb.b(&mut a, thumb.NE, busy)
    thumb.here(&mut a, skip)
    thumb.movs(&mut a, thumb.R1, 0)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_SSIENR)
    // the dummy read that puts the flash in continuous-read mode
    thumb.ldr_lit(&mut a, thumb.R1, CTRLR0_XIP_QUAD)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_CTRLR0)
    thumb.movs(&mut a, thumb.R1, 0)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_CTRLR1)       // one 32-bit frame
    thumb.ldr_lit(&mut a, thumb.R1, SPI_ENTER_QUAD)
    thumb.ldr_lit(&mut a, thumb.R0, SSI_BASE + SSI_SPI_CTRLR0)
    thumb.str(&mut a, thumb.R1, thumb.R0, 0)
    thumb.movs(&mut a, thumb.R1, 1)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_SSIENR)
    thumb.movs(&mut a, thumb.R1, CMD_READ_QUAD_IO)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_DR0)
    thumb.movs(&mut a, thumb.R1, MODE_CONTINUOUS)           // address 0, mode bits 0xA0
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_DR0)
    thumb.bl(&mut a, wait)
    thumb.movs(&mut a, thumb.R1, 0)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_SSIENR)
    // XIP: the address and the mode bits, no command
    thumb.ldr_lit(&mut a, thumb.R1, SPI_XIP_QUAD)
    thumb.ldr_lit(&mut a, thumb.R0, SSI_BASE + SSI_SPI_CTRLR0)
    thumb.str(&mut a, thumb.R1, thumb.R0, 0)
    thumb.movs(&mut a, thumb.R1, 1)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_SSIENR)
    exit(&mut a)
    wait_ssi_ready(&mut a, wait)
    read_flash_sreg(&mut a, sreg, wait)
    image(&a)
}

// boot2_generic_03h.S: serial 0x03 reads at clk_sys / 4, which every SPI
// flash answers; slower than quad I/O, and needs nothing of the chip.
#[comptime]
fn generic_03h() -> Boot2Image {
    var a = thumb.new()
    thumb.push(&mut a, 0, true)
    thumb.ldr_lit(&mut a, thumb.R3, SSI_BASE)
    thumb.movs(&mut a, thumb.R1, 0)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_SSIENR)
    thumb.movs(&mut a, thumb.R1, 4)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_BAUDR)        // SCK = clk_sys / 4
    thumb.ldr_lit(&mut a, thumb.R1, CTRLR0_XIP_STD)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_CTRLR0)
    thumb.ldr_lit(&mut a, thumb.R1, SPI_XIP_03H)
    thumb.ldr_lit(&mut a, thumb.R0, SSI_BASE + SSI_SPI_CTRLR0)
    thumb.str(&mut a, thumb.R1, thumb.R0, 0)
    thumb.movs(&mut a, thumb.R1, 0)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_CTRLR1)
    thumb.movs(&mut a, thumb.R1, 1)
    thumb.str(&mut a, thumb.R1, thumb.R3, SSI_SSIENR)
    exit(&mut a)
    image(&a)
}

const W25Q080: Boot2Image = w25q080()
const GENERIC_03H: Boot2Image = generic_03h()
