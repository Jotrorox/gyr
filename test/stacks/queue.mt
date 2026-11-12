// mote: size --stacks
// A grow-shrink stack used as a queue of pending work (docs/stacks.md
// §2): the work list of a depth-first walk, pushed and popped at its top.
// How long it gets depends on the data, so the stack is checked: each push
// compares the top with the stack's limit. Counting the nodes of the
// binary tree of the Fibonacci recursion, without recursion.
fn nodes(n: u8) -> u16 {
    var todo: [u8; >..<] = [n]
    var count: u16 = 0
    while !todo.is_empty() {
        let v = todo.pop().unwrap()
        count += 1
        if v > 1 {
            todo.push(v - 1)
            todo.push(v - 2)
        }
    }
    count
}

fn main() {
    assert(nodes(1) == 1)
    assert(nodes(5) == 15)
    assert(nodes(12) == 465)
}
