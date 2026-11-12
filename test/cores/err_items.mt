// mote: parse
// The item form of a core block (docs/cores.md §1): its program's async fn
// main and the #[isr] fns its core takes, nothing else. A plain fn, a
// static and a second main are refused where they stand, and so is a fn
// main that is not async or takes parameters; a block of items with no
// main says so at its name.

core 1 {
    // error@+1: core 1 { … } holds its async fn main and the #[isr] fns its core takes; everything else goes at the top level, where every program reaches it (docs/cores.md §1)
    fn helper() {}

    // error@+1: core 1 { … } holds its async fn main and the #[isr] fns its core takes; everything else goes at the top level, where every program reaches it (docs/cores.md §1)
    static COUNT: u8 = 0

    async fn main() {}

    // error@+1: a core block has one async fn main, where its program starts
    async fn main() {}
}

core 2 {
    // error@+1: a core block's program starts at async fn main(), with no parameters or attributes, giving nothing or never: the core runs an executor of its own (docs/cores.md §1)
    fn main(x: u8) {}
}

// error@+1: core 3 { … } with items starts its program at async fn main(), and has none (docs/cores.md §1)
core 3 {
    #[isr(TIMER_IRQ_1)]
    fn tick() {}
}

fn main() -> never {
    loop {}
}
