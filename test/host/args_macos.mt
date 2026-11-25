// mote: build --host macos-aarch64 --asm
// The same on macOS (docs/host.md §10.1): dyld calls _start as main(argc,
// argv, envp, apple), so _start stores x0, x1 and x2 into hal.host.ARGS;
// args_none.mt, which reads no argument, has a _start without the stores.
use hal.host

fn main() -> u8 {
    host.ARGS[0] as u8
}
