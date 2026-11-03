// mote: check
// S4: a task spawned from an ordinary async fn may outlive its locals.
async fn worker(x: &mut u8) { x = 1 }

async fn start() {
    var x: u8 = 0
    // error@+1: the spawned task may outlive local 'x'; spawn arguments must be rooted at a static or at a local of 'async fn main'
    spawn worker(&mut x)
}
