// mote: size
// Every symbol nothing defines, listed at once with who wants it
// (docs/link.md §5): need_a.o wants os_malloc and os_free, need_b.o (which
// need_a pulls in) os_log, os_ticks and os_malloc again, and the program
// itself wants os_version, which no object has. This listing is how a
// vendor blob's OS layer shows itself (Phase 3 task 60).
extern "C" {
    fn need_a() -> u32
    fn os_version() -> u32
}

fn main() -> never {
    var n = need_a() + os_version()
    loop {
        n += 1
    }
}
