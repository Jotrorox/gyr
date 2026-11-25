// mote: bench --host macos-aarch64
// What a #[bench] function may be (docs/tools.md §2.9): fn NAME(), a plain
// fn that takes and returns nothing. Each error is reported before anything
// is built.
#[bench]
async fn later() {} // error@+0: #[bench] fn later is async: a bench is a plain fn, which calls async code with .block() (docs/tools.md §2.9)

#[bench]
fn value() -> u8 { 1 } // error@+0: #[bench] fn value returns a value: a bench returns nothing (docs/tools.md §2.9)

#[bench]
fn two(a: u8, b: u8) {} // error@+0: #[bench] fn two takes parameters: a bench takes none (docs/tools.md §2.9)

#[bench]
fn generic<T>() {} // error@+0: #[bench] fn generic is generic (docs/tools.md §2.9)

#[bench(runs = 3)]
fn argued() {} // error@+0: #[bench] fn argued has an argument on its attribute: #[bench] takes none (docs/tools.md §2.9)

#[bench] // error@+0: #[bench] marks a fn
const C: u8 = 1
