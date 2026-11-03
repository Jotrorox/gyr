// mote: check --roots
// A reference stored behind a parameter outlives the parameter's target.
struct Bus { reg: u8 }
struct Driver { bus: &mut Bus, addr: u8 }

fn bus_of(d: &Driver) -> &Bus { d.bus }

fn main() -> u8 {
    var bus = Bus { reg: 0 }
    let d = Driver { bus: &mut bus, addr: 1 }
    let b = bus_of(&d)
    b.reg
}
