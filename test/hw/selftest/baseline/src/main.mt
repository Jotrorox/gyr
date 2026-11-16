// mote: check
// The baseline self-test (docs/hw.md §15): nothing to check, the reboot
// into BOOTSEL at once.
use selftest

async fn main() {
    let c = selftest.start()
    await selftest.pass(&c, 0.ms())
}
