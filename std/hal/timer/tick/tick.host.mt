// hal.timer's tick on a host (docs/exec.md §16): there is no timer
// interrupt. The full executor's deadlines are waits in the host's wake
// source (exec.full's start.host.mt); the micro executor, whose waits
// count this tick, does not run on a host. TICK is the executor's clock,
// one microsecond.

pub const TICK: Duration = 1.us()

// A wait on the tick: on a part it binds the tick's handler; a host has
// none to bind.
pub fn wanted() {}
