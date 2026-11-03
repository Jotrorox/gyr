// mote: check --std stdlib
// Everything here resolves. Items are used before they are declared,
// imports take every form, and locals follow block, pattern and loop scope.

use sensor
use sensor.{read, Reading, LIMIT}
use util.{self as u, clamp}
use hal.gpio
use sht40

#[isr(PCINT0, budget = 12.cycles())]
fn on_change() { count.store(count.load() + 1) }

#[test]
fn main() -> never {
    let led = gpio.pin(PIN)
    var last: Option<Reading> = None
    loop {
        let r = read()
        if let Some(prev) = last {
            if prev.celsius != r.celsius { toggle(&led) }
        }
        match classify(r.celsius) {
            Level.Cold => {}
            Level.Ok(c) | Level.Hot(c) => { last = Some(Reading { raw: r.raw, celsius: c }) }
        }
        for i in 0..MAX { if u.hot() { break } }
        let total = sum(&[1, 2, 3])
        let doubled = map(total) { x => x * 2 }
        last = if doubled > LIMIT { None } else { last }
    }
}

fn classify(c: i16) -> Level {
    match c {
        LIMIT => Level.Hot(c),
        0..20 => Level.Cold,
        _ => Level.Ok(clamp(c, sensor.LIMIT)),
    }
}

fn toggle(p: &gpio.Pin) {}

fn sum<T: Int>(xs: &[T]) -> T { xs.fold(0) { acc, b => acc + b } }

fn map(x: i16, f: fn(i16) -> i16) -> i16 { f(x) }

fn buffer(N: usize) -> type { [u8; N] }

fn probe(dev: &sht40.Dev) -> Result<(), sht40.Error> {
    let (a, b) = (1, 2)
    let Pair { left, right: r } = Pair { left: a, right: b }
    let [first, ..rest] = [left, r]
    Ok(())
}

struct Pair { left: u8, right: u8 }

enum Level { Cold, Ok(i16), Hot(i16) }

const PIN: u8 = 3
const MAX = 10
static count: Atomic<u8> = Atomic.new(0)
