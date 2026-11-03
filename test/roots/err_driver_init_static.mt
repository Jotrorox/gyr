// mote: check
// init keeps the driver in a static, so its bus must be static too.
struct Bus { reg: u8 }
struct Driver { bus: &mut Bus, addr: u8 }

fn driver(bus: &mut Bus, addr: u8) -> Driver { Driver { bus: bus, addr: addr } }

static var DRV: ?Driver = None

fn init(bus: &mut Bus) { DRV = Some(driver(bus, 0x44)) }

fn main() {
    var bus = Bus { reg: 0 }
    // error@+1: the call of 'init' stores a reference to local 'bus' in static 'DRV', which outlives it
    init(&mut bus)
}
