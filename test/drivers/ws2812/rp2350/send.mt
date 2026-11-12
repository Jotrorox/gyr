// mote: check
// The ws2812 driver's send from a task (docs/drivers.md §9.3): async fn
// main awaits room in PIO's FIFO for each of 16 pixels, so the core
// sleeps in WFI while the program sends (from the tenth pixel on the
// joined FIFO and the shift register are full) and PIO0_IRQ_0 wakes it;
// send.run.sim decodes the two frames.
use ws2812
use ws2812.Rgb

async fn main() -> never {
    var strip = ws2812.driver(pin = GPIO16, count = 16)
    var px: [Rgb; 16] = [Rgb { r: 0, g: 0, b: 0 }; 16]
    var n: u8 = 0
    loop {
        var i: usize = 0
        while i < 16 {
            px[i] = Rgb { r: n, g: i as u8, b: 255 - n }
            i += 1
        }
        await strip.send(&px)
        n +%= 1
    }
}
