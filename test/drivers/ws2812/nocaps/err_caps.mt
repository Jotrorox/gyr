// mote: check --target plain --std ../../../../std
// The ws2812 driver requires "programs | exact-timing" (docs/drivers.md
// §9.2): PIO or the like, or a core whose cycles can be counted for the
// cpu engine. plain, a part whose manifest declares no capabilities, has
// neither, and the package is refused at its use, naming both (the note
// at the package's requires names its mote.toml by an absolute path, so
// this case has annotations and no .expected).
use ws2812 // error@+0: package 'ws2812' cannot be used on the plain: it requires programs | exact-timing, and the plain has none of them (it has: ram = 512 B, flash = 8 KB, cores = 1)

fn main() -> never {
    loop {}
}
