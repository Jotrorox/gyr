// mote: check --roots
// A driver stores &mut Bus across calls; the bus is a static, so the
// driver can live anywhere.
struct Bus { reg: u8 }
struct Driver { bus: &mut Bus, addr: u8 }

fn driver(bus: &mut Bus, addr: u8) -> Driver { Driver { bus: bus, addr: addr } }
fn read(d: &mut Driver) -> u8 {
    d.bus.reg = d.addr
    d.bus.reg
}

static var BUS: Bus = Bus { reg: 0 }
static var DRV: ?Driver = None

fn main() -> u8 {
    var d = driver(&mut BUS, 0x44)
    let a = d.read()
    let b = d.read()
    DRV = Some(driver(&mut BUS, 0x45))
    a +% b
}
