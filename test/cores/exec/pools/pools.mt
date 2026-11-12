// mote: size --stacks
// Core 1's executor spawns twelve clients from the dynamic pool on the
// pinned stack `clients`, each finishing after its own time, so the pool
// frees its instances in any order and the later ones reuse them; each
// client sums a growing array of its own on a data stack, which core 0's
// main does too, on another stack (a core is a context of its own,
// docs/stacks.md §3.3). GPIO2 toggles per client that sums right (and
// GPIO3 high on one that does not); GPIO1 per round of core 0's.
use hal.{gpio, timer}

static DONE: Atomic<u8> = Atomic.new(0)

fn sum_to(n: u8) -> u32 {
    var xs: [u32; >..] = []
    var i: u8 = 1
    while i <= n {
        xs.push(i as u32)
        i += 1
    }
    var s: u32 = 0
    for x in xs {
        s += x
    }
    s
}

// Core 0's own: a function that declares a growing array runs in one
// context (docs/stacks.md §3.3).
fn sum0(n: u8) -> u32 {
    var xs: [u32; >..] = []
    var i: u8 = 1
    while i <= n {
        xs.push(i as u32)
        i += 1
    }
    var s: u32 = 0
    for x in xs {
        s += x
    }
    s
}

#[pool(dynamic, stack = clients)]
async fn client(id: u8) -> u8 {
    await timer.after(((13 - id) as u32 * 20).us())
    if sum_to(id) == (id as u32) * (id as u32 + 1) / 2 {
        DONE.add(1)
    }
    id
}

core 1 {
    async fn main() -> never {
        let ok = gpio.pin(GPIO2).output()
        let bad = gpio.pin(GPIO3).output()
        var id: u8 = 1
        var seen: u8 = 0
        while id <= 12 {
            match spawn client(id) {
                Ok(_) => { id += 1 }
                Err(_) => { await timer.after(50.us()) }
            }
            while DONE.load() > seen {
                ok.toggle()
                seen += 1
            }
        }
        loop {
            while DONE.load() > seen {
                ok.toggle()
                seen += 1
            }
            if seen > 12 { bad.set(true) }
            await timer.after(100.us())
        }
    }
}

async fn main() -> never {
    let led = gpio.pin(GPIO1).output()
    var n: u8 = 1
    loop {
        if sum0(n) == (n as u32) * (n as u32 + 1) / 2 { led.toggle() }
        n = if n == 20 { 1 } else { n + 1 }
        await timer.after(200.us())
    }
}
