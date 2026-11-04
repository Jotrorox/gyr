// mote: check
// async fn main is the program's first task (doc.pdf, "Concurrency"), and
// nothing spawns it: that is what makes its once-run spawns always Ok
// (docs/async.md §6).
async fn again() {
    // error@+1: async fn main is the program's first task; it cannot be spawned
    spawn main()
}
async fn main() {
    await again()
}
