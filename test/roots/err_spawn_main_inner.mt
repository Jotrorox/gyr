// mote: check
// Only main's outer locals qualify.
async fn worker(x: &mut u8) { x = 1 }

async fn main() {
    var i: u8 = 0
    while i < 2 {
        var x: u8 = i
        // error@+1: the spawned task may outlive local 'x'; spawn arguments must be rooted at a static or at a local of 'async fn main'
        spawn worker(&mut x)
        i += 1
    }
}
