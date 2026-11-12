// mote: check --cores
// A Watch shared by two cores (docs/cores.md §4a): core 0's main sets 200
// readings; core 1's main awaits newer() over and over, a value set after
// the one it last saw (its Seen), and a second task of core 0 awaits
// changed(), a value set after its wait began. A reader slower than
// the writer skips values but never sees one torn (b is always 7 * a, the
// padding a), never sees them go back, and ends at the latest: GPIO2 high
// once core 1 has seen 200 and GPIO5 once core 0's reader has (woken on
// its own core, wake.local), GPIO3 (core 1) or GPIO6 (core 0) high on anything wrong; core 1 toggles
// GPIO4 per value it sees. Speeds from pins (test/cores/exec/run.sh):
// GPIO10 high, the writer sets every 30 us (else 3 us); GPIO11 high, core
// 1 takes 25 us over each value.
use hal.{gpio, timer}
use sync.{Seen, Watch}
use sync

struct Reading {
    a: u32,
    b: u32,
    pad: [u32; 6],
}

static latest: shared Watch<Reading> = Watch.new()

fn sound(r: &Reading, last: u32) -> bool {
    r.b == r.a * 7 && r.a > last && r.pad[0] == r.a && r.pad[5] == r.a
}

core 1 {
    async fn main() -> never {
        let done = gpio.pin(GPIO2).output()
        let bad = gpio.pin(GPIO3).output()
        let seen = gpio.pin(GPIO4).output()
        let slow = gpio.pin(GPIO11).input()
        let lag: u64 = if slow.is_high() { 25 } else { 0 }
        var last: u32 = 0
        var at: Seen = sync.seen()
        loop {
            let r = await latest.newer(&mut at)
            if !sound(&r, last) { bad.set(true) }
            last = r.a
            seen.toggle()
            if r.a == 200 { done.set(true) }
            if lag != 0 { lag.us().spin() }
        }
    }
}

async fn reader(done: gpio.Output, bad: gpio.Output) -> never {
    var d = done
    var b = bad
    var last: u32 = 0
    loop {
        let r = await latest.changed()
        if !sound(&r, last) { b.set(true) }
        last = r.a
        if r.a == 200 { d.set(true) }
    }
}

async fn main() {
    spawn reader(gpio.pin(GPIO5).output(), gpio.pin(GPIO6).output())
    let slow = gpio.pin(GPIO10).input()
    let pace: u64 = if slow.is_high() { 30 } else { 3 }
    var n: u32 = 1
    while n <= 200 {
        latest.set(Reading { a: n, b: n * 7, pad: [n; 6] })
        n += 1
        await timer.after(pace.us())
    }
    slow.leak()
}
