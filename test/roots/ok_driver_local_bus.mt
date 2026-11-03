// mote: check --roots
// A bus local to main and a driver in the same scope.
struct Bus { reg: u8 }
struct Driver { bus: &mut Bus, addr: u8 }

fn driver(bus: &mut Bus, addr: u8) -> Driver { Driver { bus: bus, addr: addr } }
fn read(d: &mut Driver) -> u8 {
    d.bus.reg = d.addr
    d.bus.reg
}

fn main() -> u8 {
    var bus = Bus { reg: 0 }
    var d = driver(&mut bus, 0x44)
    var t: u8 = 0
    var i: u8 = 0
    while i < 4 {
        t +%= d.read()
        i += 1
    }
    t
}
