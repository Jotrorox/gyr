// The ws2812 driver under `mote test` (docs/drivers.md §9.7): the word a
// pixel becomes, green, red, blue from bit 31 down, as the WS2812 takes
// them. The frames on a pin are the golden cases' (test/drivers/ws2812),
// whose scripts decode them with the simulators' ws2812 decoder.
use ws2812
use ws2812.Rgb

#[test]
fn green_red_blue() {
    assert(ws2812.grb(&Rgb { r: 0x12, g: 0x34, b: 0x56 }) == 0x3412_5600)
}

#[test]
fn one_channel_each() {
    assert(ws2812.grb(&Rgb { r: 0xFF, g: 0, b: 0 }) == 0x00FF_0000)
    assert(ws2812.grb(&Rgb { r: 0, g: 0xFF, b: 0 }) == 0xFF00_0000)
    assert(ws2812.grb(&Rgb { r: 0, g: 0, b: 0xFF }) == 0x0000_FF00)
}

#[test]
fn white_and_off() {
    assert(ws2812.grb(&Rgb { r: 255, g: 255, b: 255 }) == 0xFFFF_FF00)
    assert(ws2812.grb(&Rgb { r: 0, g: 0, b: 0 }) == 0)
}
