// mote: size
// The concept's LP-core beacon (doc.pdf: "the same beacon, sampling on the
// LP core while the HP core sleeps"; Phase 3 task 59, docs/cores.md §11).
// The LP core (20 MHz, 16 KB, Tier 0, the micro executor) samples the
// SHT40 on the LP I2C every 10 s into a shared Spsc in lp_sram, which deep
// sleep keeps, and asks for the HP core once six samples wait; the HP
// core, which starts from reset at every wake, drains them and deep-sleeps
// again. What differs from doc.pdf: the HP core logs each sample on the
// USB-Serial-JTAG console instead of advertising it over BLE (the C6's
// radio blobs are not in the tree: task 61's beacon is the C3's), the LP
// pins are GPIO6 and GPIO7 (the manifest names the LP pins by their GPIO),
// `lp.i2c(…)` stands for `lp.i2c0.configure(100.khz(), …)`, the LP core's
// timer.after is hal.timer's (its tick is the LP timer), and the uses of
// fmt, timer, usbjtag and sync.Spsc are written out.
use fmt
use hal.{lp, power, timer, usbjtag}
use sht40
use sync.Spsc
use common.frame

static samples: shared Spsc<frame.Sample, 8> in lp_sram = Spsc.new()   // survives deep sleep; both cores reach it

core lp {
    async fn main() -> never {
        var bus = lp.i2c(GPIO6, GPIO7)    // LP_GPIO6, LP_GPIO7: only this core may claim them
        var sensor = sht40.new(&mut bus)  // the same Tier 0 driver as on the HP core
        var seq: u16 = 0
        loop {
            if let Ok(t) = await sensor.read_celsius() {
                _ = samples.try_push(frame.Sample { seq: seq, temp: t, node: "c6-roof" })
                seq +%= 1
            }
            if samples.len() >= 6 { power.wake(core.hp) }
            await timer.after(10.s())     // the HP core is off meanwhile
        }
    }
}

async fn main() -> never {                // HP core; runs again from reset after each wake
    var log = fmt.logger(usbjtag.tx())
    if power.wake_cause() == Some(core.lp) {
        while let Some(s) = samples.try_pop() {
            log.info("sample {}: {} C", s.seq, s.temp)
            await timer.after(200.ms())
        }
    } else {
        log.info("first boot: the LP core samples")
        core.lp.start()                   // first boot: copies the LP image into LP RAM and starts it
    }
    power.sleep(Mode.DeepSleep, wake_on = [core.lp])   // type `never` on this part: waking is a reset
}
