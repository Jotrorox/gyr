// mote: check --roots
// The same init with a static bus.
struct Bus { reg: u8 }
struct Driver { bus: &mut Bus, addr: u8 }

fn driver(bus: &mut Bus, addr: u8) -> Driver { Driver { bus: bus, addr: addr } }

static var DRV: ?Driver = None
static var BUS: Bus = Bus { reg: 0 }

fn init(bus: &mut Bus) { DRV = Some(driver(bus, 0x44)) }

fn main() { init(&mut BUS) }
