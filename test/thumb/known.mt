// mote: build --target rp2040 --asm
// What the selection's size work leaves (docs/thumb.md §2, §6.9): TIMER's
// registers share one literal, the start of their 128-byte window
// (0x40054000), whatever order they are written in; the base is loaded
// once for the stores that follow it, and a constant already in its
// register (0x1000, made by movs ; lsls) is not made again; a label only
// fallen into keeps both, one a branch targets forgets them.
fn main() -> never {
    RESETS_RESET.timer = 0
    while RESETS_RESET_DONE.timer == 0 {}
    TIMER_ALARM1 = 0x1000
    TIMER_ALARM0 = 0x1000
    TIMER_INTE = 3
    TIMER_ALARM2 = 0x1000
    loop {}
}
