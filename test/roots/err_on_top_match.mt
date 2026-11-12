// mote: check
// The one-on-top rule (docs/stacks.md §3, checked with root inference): a
// reference that a match may bind to either of two arrays puts them on
// one stack; 'fill' pushes through it while 'top' is above 'bottom'.
fn fill(xs: &mut [u8; >..]) { xs.push(1) }

fn main() {
    var bottom: [u8; >..] = []
    var top: [u8; >..] = [9]
    let k: u8 = 1
    let r = match k {
        0 => &mut top,
        _ => &mut bottom,
    }
    // error@+1: this call of 'fill' pushes onto 'bottom' while 'top' is on top of its data stack
    fill(r)
}
