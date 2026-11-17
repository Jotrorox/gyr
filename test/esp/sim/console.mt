// mote: size --std ../../../std --target esp32c3
// The USB-Serial-JTAG console on the ESP32-C3 (Phase 3 task 56; docs/fmt.md
// §5): std.fmt's deferred log on hal.usbjtag's port, decoded by mote sim
// from the host's bytes as mote flash --monitor decodes a board's. The
// image places what it reads from flash in the cache's data window (drom),
// .data in dram, and the #[ram] function in iram, dram's bytes fetched as
// instructions (docs/rv32.md §2.1, §8): mote size's table shows where.
use fmt
use hal.{timer, usbjtag}

static var boots: u32 = 7
const SQUARES: [u32; 4] = [0, 1, 4, 9]

#[ram]
fn twice(x: u32) -> u32 { x * 2 }

fn main() -> never {
    var log = fmt.logger(usbjtag.tx())
    var n: u32 = 0
    log.info("console up, boots {}", boots)
    loop {
        n = twice(n) +% 1
        log.info("tick {}, square {}", n, SQUARES[n & 3])
        timer.delay(1.ms())
    }
}
