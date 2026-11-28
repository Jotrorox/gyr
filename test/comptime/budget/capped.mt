// mote: check --comptime
// A capped array holds what was pushed into it, not its capacity: three
// values of a [u32; ..1000000] fit the 65536 bytes of memory this
// directory's budget allows (docs/comptime.md §3), as the SPIR-V writer's
// sections (32768 words of room each) need. Past the capacity, push gives
// None.
const HELD: u32 = comptime held()
const FULL: bool = comptime full()

#[comptime]
fn held() -> u32 {
    var a: [u32; ..1000000] = []
    a.push(1)
    a.push(2)
    var b: [u32; ..1000000] = [3]
    b.push(4)
    a.len() as u32 + b.len() as u32 + a[1] + b[1]
}

#[comptime]
fn full() -> bool {
    var a: [u8; ..2] = [1]
    let _ = a.push(2)
    a.push(3).is_none()
}

fn main() {}
