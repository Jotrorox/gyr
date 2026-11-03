// mote: check
fn work() {}
async fn main() {
    // error@+1: spawn needs a call of an async fn; 'work' is not async
    spawn work()
}
