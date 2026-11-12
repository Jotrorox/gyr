// The full executor's clock on an AVR part (docs/exec.md §14.4): the
// micro executor's tick, Timer0's overflow every 256 × 64 cycles (1.024 ms
// at 16 MHz), counted in NOW by its handler (hal.timer.tick), which also
// raises the alarm when NOW reaches the queue's head. The tick is the
// resolution: Timer0's overflow at clock / 64, or the prescaler [std]
// tick names (8, 256, 1024: the manifest's TICK_PRESCALER).

static NOW: Atomic<u32> = Atomic.new(0)
static ALARM_AT: Atomic<u32> = Atomic.new(0)
static ARMED: Atomic<bool> = Atomic.new(false)

// [std] tick (docs/exec.md §14.4), configured from mote.toml (0: not
// given): Timer0's prescaler, 64 by default (the manifest's exec_tick
// writes the same, its TICK_CS).
pub const STD_TICK_US: u32 = 0
pub const TICK_PRESCALER: u32 = if STD_TICK_US == 0 { 64 } else { (STD_TICK_US as u64 * (DEVICE.clock / 1.hz()) as u64 / 256_000_000) as u32 }

// One tick, from the device's clock: 256 × 64 cycles, or 256 × the
// prescaler [std] tick asks for (hal.timer.tick's TICK).
const TICK: Duration = (256_000_000_000 * TICK_PRESCALER as u64 / (DEVICE.clock / 1.hz()) as u64).ns()

// The ticks a wait of d counts: d / TICK + 1 (the first may come at once).
pub fn ticks_of(d: Duration) -> u64 { d / TICK + 1 }

pub fn now() -> u32 { NOW.load() }

// The alarm at tick at; at once when at has come already.
pub fn alarm(at: u32) {
    ALARM_AT.store(at)
    ARMED.store(true)
    if due(at) {
        alarm_fired()
    }
}

// The tick's handler (hal.timer.tick): one more tick, and the alarm.
#[isr_safe]
pub fn clock_tick() {
    NOW.add(1)
    if ARMED.load() && NOW.load() == ALARM_AT.load() {
        ARMED.store(false)
        alarm_fired()
    }
}

// What event.lock() masks to: an AVR part has no priority executors
// (docs/exec.md §15), and its one interrupt level masks all.
pub fn exec_ceiling() -> u8 { 0 }
