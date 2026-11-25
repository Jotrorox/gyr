// mote: size --host linux-aarch64 --check-roots
// A --check-roots image (docs/host.md §13): the data stacks' region _start
// maps, with a guard page above its one stack, and main's own stack, sized
// from main's frame (no C call: a Linux image's boundary is svc) and 256
// bytes more, with a guard of 64 KB below it.
fn sum(xs: &[u32]) -> u32 {
    var t: u32 = 0
    for x in xs { t = t + x }
    t
}

fn main() -> u8 {
    var xs: [u32; >..] = []
    for i in 0..10 { xs.push(i) }
    sum(&xs) as u8
}
