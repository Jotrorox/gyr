// mote: size --stacks
// max = N on the declaration bounds an array the count cannot (docs/stacks.md
// §4): 'line' is filled in a loop that ends on the data, so each push
// compares the length with 16 and traps past it, and the stack is sized
// for 16 bytes: proven, with no compare against the stack's limit. 'nums'
// declares max = 8 and its pushes are counted at 4: no compare at all.
fn read(src: &[u8], line: &mut [u8; >..]) {
    var i: usize = 0
    while i < src.len() && src[i] != 10 {
        line.push(src[i])
        i += 1
    }
}

fn main() {
    let text: [u8; 6] = [104, 105, 10, 120, 120, 120]
    var line: [u8; >..] = [] max = 16
    read(&text, &mut line)
    assert(line.len() == 2)
    var nums: [u16; >..] = [] max = 8
    for i in 0..4 { nums.push(i) }
    assert(nums.len() == 4)
}
