// mote: ir
// #[pool(N)] slots are shared by all the function's spawn sites; more
// sites than slots is an error that names the fix.
#[pool(1)]
async fn worker() {}

async fn main() {
    spawn worker()
    // error@+1: async fn worker has 2 spawn sites but #[pool(1)] reserves only 1 slot; raise N in #[pool(N)]
    spawn worker()
}
