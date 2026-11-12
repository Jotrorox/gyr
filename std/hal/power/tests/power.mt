// hal.power on the RP2040 and the RP2350 under mote test (docs/exec.md
// §13): sleep is WFI, which the next interrupt (here the tick's, every
// millisecond) ends; after power-on wake_cause() is None.
use hal.{power, timer}

#[test]
fn sleep_until_the_tick() {
    timer.after(1.ms()).block()      // the tick runs
    let t0 = tick_us()
    power.sleep(Mode.Idle, wake_on = [TIMER_IRQ_0])
    let dt = tick_us() -% t0
    assert(dt <= 1001)
}

#[test]
fn power_on_is_no_cause() {
    assert(power.wake_cause() == None)
}
