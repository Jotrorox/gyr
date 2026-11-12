// mote: size --stacks
// max = on a sequential array bounds its bytes (docs/enums.md §7): a push
// in a while loop is not counted, so each compares the byte length with
// 12 minus the size of its variant (a Key is 2 bytes) and traps past it;
// the loop stops before. The second array is counted: three written-out
// variants, 1 + 2 + 2 = 5 bytes, within its max = 8, so its pushes
// compare nothing.
enum Event { Tick, Key(u8) }

fn main() {
    var keys: [Event..; >..] = [] max = 12
    var k: u8 = 0
    while keys.byte_len() + 2 <= 12 {
        keys.push(Event.Key(k))
        k += 1
    }
    assert(k == 6 && keys.byte_len() == 12)
    var few: [Event..; >..] = [Event.Tick] max = 8
    few.push(Event.Key(1))
    few.push(Event.Key(2))
    assert(few.byte_len() == 5)
}
