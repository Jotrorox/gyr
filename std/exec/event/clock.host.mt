// The full executor's clock on a host (docs/exec.md §16): the host's
// monotonic clock in microseconds (os.clock), cut to the u32 the timer
// queue keeps (it wraps every 71.6 minutes; deadlines are wrap-safe and
// lie less than 2^31 ticks ahead, docs/exec.md §14.4). The alarm is no
// interrupt: the executor's idle (exec.full's start.host.mt) blocks in the
// wake source until the armed deadline, then raises it with alarm_due.

use os.clock

static var ALARM_AT: u32 = 0
static var ARMED: bool = false

// The ticks a wait of d counts: d in microseconds, plus one (the clock
// may be about to step).
pub fn ticks_of(d: Duration) -> u64 { d / 1.us() + 1 }

pub fn now() -> u32 { clock.monotonic_us() as u32 }

// The alarm at tick at; at once when at has come already.
pub fn alarm(at: u32) {
    ALARM_AT = at
    ARMED = true
    if due(at) {
        ARMED = false
        alarm_fired()
    }
}

// The armed deadline has come: the alarm goes off, as its interrupt
// would on a part.
pub fn alarm_due() {
    if ARMED && due(ALARM_AT) {
        ARMED = false
        alarm_fired()
    }
}

// How long the executor may sleep: the microseconds to the armed
// deadline (0 when it has come), or -1 with none armed.
pub fn alarm_wait_us() -> i64 {
    if !ARMED {
        return -1
    }
    let left = (ALARM_AT -% now()) as i32
    if left <= 0 { 0 } else { left as i64 }
}

// A host has one executor level (docs/exec.md §15 is a Cortex-M part's).
pub fn exec_ceiling() -> u8 { 0 }
