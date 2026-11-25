// mote: build --host macos-aarch64 --asm
// A program that reads no argument (docs/host.md §10.1): hal.host.ARGS is
// not reached, so _start keeps nothing of argc, argv or envp (beside
// args_macos.mt).
static var N: u8 = 0

fn main() -> u8 {
    N += 1
    N
}
