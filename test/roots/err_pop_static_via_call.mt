// mote: check
// A callee that pops a static truncates it for every caller.
static var STACK: [u8; ..8] = []

fn drop_top() { STACK.pop() }

fn main() -> u8 {
    STACK.push(1)
    let r = &STACK[0]
    drop_top()
    // error@+1: 'r' is used after static 'STACK' was truncated on line 10
    r +% 0
}
