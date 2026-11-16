// mote: check
// What mote.toml's [target], [target.PART] and [flash] refuse
// (docs/manifest.md §10, docs/flash.md §2); the errors are at the lines of
// mote.toml.
// error@3: [target] clock must be a clock in Hz, kHz or MHz, as in clock = "16.5MHz", not "16.5"
// error@7: [target.attiny85] clock = "dynamic" (a clock changed at run time) is not in Phase 1
// error@8: unknown key 'speed' in [target.attiny85]; Phase 1 overrides clock
// error@11: [flash] programmer must be "stk500v1" (an Arduino running ArduinoISP), "arduino" (a bootloader speaking STK500v1, as the Uno's optiboot), "micronucleus" (a USB bootloader, through avrdude), "uf2" (a UF2 file copied to the boot ROM's USB drive), "cmsis-dap" (a debug probe over SWD) or "esp" (an ESP part's ROM loader, docs/esp.md §9), not "usbasp"
// error@12: [flash] bootloader must be the address where the bootloader starts, as in bootloader = 0x1780
// error@13: unknown key 'port' in [flash]; expected programmer, bootloader or baud
// error@14: [flash] baud must be the programmer's rate, as in baud = 115200
fn main() -> never { loop {} }
