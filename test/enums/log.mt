// mote: size --stacks
// A message log on a data stack (docs/enums.md §3, §7): a grow-shrink
// array of Event.. that a loop fills with values made elsewhere (not
// written out, so each push tests the tag and counts the largest
// variant, 5 bytes), emptied with clear() and filled again; a for loop
// over it while it grows sees the elements it started with.
enum Event { Tick, Key(u8), Temp(i16, u16) }

fn event(i: u8) -> Event {
    if i % 3 == 0 {
        Event.Tick
    } else if i % 3 == 1 {
        Event.Key(i)
    } else {
        Event.Temp(-(i as i16), 1000)
    }
}

fn keys(xs: &[Event..]) -> u16 {
    var t: u16 = 0
    for e in xs {
        match e {
            Event.Key(k) => {
                t += k as u16
            }
            Event.Temp(c, _) => {
                t += (-c) as u16
            }
            Event.Tick => {}
        }
    }
    t
}

fn main() {
    var log: [Event..; >..<] = [Event.Tick]
    for i in 0..9 {
        log.push(event(i))
    }
    assert(log.byte_len() == 1 + 3 * (1 + 2 + 5))
    assert(keys(&log) == 1 + 2 + 4 + 5 + 7 + 8)
    var n: u8 = 0
    for e in &log {
        n += 1
        if n < 4 {
            log.push(Event.Tick)
        }
    }
    assert(n == 10)
    assert(log.byte_len() == 28)
    log.clear()
    assert(log.is_empty())
    log.push(Event.Key(40))
    log.push(event(2))
    assert(keys(&log) == 42)
}
