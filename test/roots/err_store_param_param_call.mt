// mote: check
// The constraint from `set` fails at this call: 'y' ends before 'h'.
struct Holder { r: &u8, n: u8 }

fn set(h: &mut Holder, v: &u8) { h.r = v }

fn main() -> u8 {
    let x: u8 = 1
    var h = Holder { r: &x, n: 0 }
    {
        let y: u8 = 2
        // error@+1: the call of 'set' stores a reference to local 'y' in local 'h', which outlives it
        set(&mut h, &y)
    }
    h.n
}
