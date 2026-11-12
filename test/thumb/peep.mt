// mote: build --sim --asm --target rp2040
// The machine-level clean-up after selection on ARMv6-M (docs/thumb.md
// §6.13), in main's listing: TIMER's base goes once into r4, a register
// main does not otherwise use, and its five loads go (tick's inlined
// copies included); the loop over `bytes` indexes it by register (`ldrb
// r1, [r2, r1]`: the address add folded into the load, the moves of the
// index left out), tests at the bottom without a uxtb (§6.1), and makes
// the table's address by movs ; lsls (its literal's only load); the
// stores to `alarms` take their offsets from one base. The clock's
// start-up (hal.devices.rp2040.clock_init) shows more: its wait loops
// read through the base already in r1, whose loads are left out, and
// the constant 1 sits in r2 for its three stores. peep.run.sim checks
// what main computes.
static var bytes: [u8; 8] = [3, 1, 4, 1, 5, 9, 2, 6]
static var sum: u32 = 0
static var alarms: [u32; 4] = [0, 0, 0, 0]

fn tick() {
    TIMER_ALARM3 = TIMER_ALARM3 +% 1
}

fn main() {
    RESETS_RESET.timer = 0
    while RESETS_RESET_DONE.timer == 0 {}
    TIMER_ALARM0 = 5
    tick()
    TIMER_ALARM1 = 6
    tick()
    TIMER_ALARM2 = 7
    var s: u32 = 0
    for i in 0..8 {
        s = s +% bytes[i] as u32
    }
    sum = s
    alarms[0] = TIMER_ALARM0
    alarms[1] = TIMER_ALARM1
    alarms[2] = TIMER_ALARM2
    alarms[3] = TIMER_ALARM3
}
