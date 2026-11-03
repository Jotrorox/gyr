// mote: check --roots
// Statics, and the outer locals of async fn main, live as long as any task.
async fn worker(x: &mut u8) { x = 1 }

static var COUNT: u8 = 0

async fn main() {
    var x: u8 = 0
    spawn worker(&mut x)
    spawn worker(&mut COUNT)
}
