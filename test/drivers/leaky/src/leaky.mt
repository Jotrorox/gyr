// mote: check --target attiny85
// The leaky driver (test/drivers/leaky.mt): it waits with hal.timer, a
// HAL module that is not hal.traits.
use hal.timer
use hal.{traits.I2cBus}

pub fn settle() { timer.delay(1.ms()) }
