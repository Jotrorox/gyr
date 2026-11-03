// mote: check
// T1: a reference into an array may not be used after a pop.
struct Frame { x: u8, y: u8 }

fn main() -> u8 {
    var stack: [Frame; >..<] = []
    stack.push(Frame { x: 1, y: 2 })
    let top = &stack[0]
    stack.pop()
    // error@+1: 'top' is used after local 'stack' was truncated on line 9
    top.x
}
