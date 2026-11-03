// mote: check
// The driver outlives the bus it holds.
struct Bus { reg: u8 }
struct Driver { bus: &mut Bus, addr: u8 }

fn driver(bus: &mut Bus, addr: u8) -> Driver { Driver { bus: bus, addr: addr } }

static var SPARE: Bus = Bus { reg: 0 }

fn main() -> u8 {
    var d = driver(&mut SPARE, 1)
    {
        var bus = Bus { reg: 0 }
        // error@+1: cannot store a reference to local 'bus' in local 'd', which outlives it
        d = driver(&mut bus, 2)
    }
    d.addr
}
