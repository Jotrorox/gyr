// mote: check --target rp2350
// Crc32 in the simulator (docs/accel.md §9): crc32.of over "123456789",
// its four bytes out on GPIO0, most significant first. The check value of
// CRC-32 (IEEE 802.3) is 0xCBF43926. On the RP2350 and the RP2040 of
// is the DMA sniffer's (crc32.run.sim, rp2040_crc32.run.sim: nine
// transfers on DMA11); on the ATtiny85 the table's (std/math/crc32/tests).
use hal.uart
use std.math.crc32

const CHECK: [u8; 9] = "123456789"

async fn main() {
    var tx = uart.tx(GPIO0, baud = 115200)
    let c = await crc32.of(&CHECK)
    await tx.write((c >> 24) as u8)
    await tx.write((c >> 16) as u8)
    await tx.write((c >> 8) as u8)
    await tx.write(c as u8)
    tx.leak()
}
