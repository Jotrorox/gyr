// mote: build --host linux-aarch64 --asm
// A program that reads its arguments (docs/host.md §10.1): hal.host.ARGS
// is reached, so _start keeps argc, argv and envp there from the initial
// stack (argc at [sp], argv after it, envp after argv's NULL) before it
// calls main. hello.mt, which reads none, has none of this in its _start.
use hal.host

fn main() -> u8 {
    host.ARGS[0] as u8
}
