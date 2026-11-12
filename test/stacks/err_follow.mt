// mote: check
// A push must name its array (docs/stacks.md §3.1): through a call's
// result the pass cannot tell which array, or which stack, it is.
fn pick(a: &mut [u8; >..]) -> &mut [u8; >..] { a }

fn main() {
    var a: [u8; >..] = []
    // error@+1: cannot tell which growing array this push grows: push onto a local array, a parameter, or a local reference to one of them (docs/stacks.md §3.1)
    pick(&mut a).push(1)
}
