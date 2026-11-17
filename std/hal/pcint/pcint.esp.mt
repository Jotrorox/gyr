// Pin interrupts on an ESP part (docs/manifest.md §24.6): pcint.mt's
// interface on the GPIO block, where every pin interrupts on the one source
// GPIO and asks for a rising or falling edge, either edge (change) or the
// low level in its GPIO_PINn's int_type (1, 2, 3, 4), with int_ena's CPU
// bit (bit 13) on (TRM "IO MUX and GPIO Matrix"). enable clears a status
// bit latched before; #[sense] checks the sense against the manifest's
// INTERRUPTS. The source's CPU line is the startup's (docs/rv32.md §4.1).

use hal.device.Edge
use hal.gpio
use hal.gpio.Input

fn int_type(edge: Edge) -> u32 {
    if edge == Edge.Low { 4 } else if edge == Edge.Falling { 2 } else if edge == Edge.Rising { 1 } else { 3 }
}

#[sense(edge, GPIO)]
pub fn enable(i: &Input, edge: Edge = change) {
    GPIO_STATUS_W1TC = i.mask
    gpio.pad(i.bit, int_type(edge) << 7 | 1 << 13)
}

pub fn disable(i: &Input) {
    gpio.pad(i.bit, 0)
    GPIO_STATUS_W1TC = i.mask
}
