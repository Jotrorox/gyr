// mote: build --asm --debug --sim
// The write hook's side table with .ramtext (docs/thumb.md §9, §15): once
// the startup has copied it, .ramtext is code, so no store may reach it,
// from flash (from the end of __reset to the end of the code) or from
// SRAM. hook.run.sim runs the program with its own table, silently (the
// startup's copy is outside both ranges); hook_bad.run.sim with a table
// whose first range wrongly starts at __reset, so each word the startup
// copies into .ramtext is reported.
static var out: u32 = 0

#[ram]
fn twice(a: u32) -> u32 { a +% a }

fn main() {
    out = twice(out +% 21)
}
