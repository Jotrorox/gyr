// mote: build --host macos-aarch64 --asm
// A variadic C function's arguments after its fixed ones go on the stack
// on Darwin (docs/host.md §9): open(path, flags, mode)'s mode is stored at
// [sp] before the call through open's bound pointer, the path and flags
// in x0 and x1. The manifest's VARIADIC says open has two fixed
// arguments; before it, the mode went in x2, where Darwin's open does not
// look, and a file it created got whatever mode the stack held.
use hal.host.fd_into_raw

const PATH: [u8; 6] = [47, 116, 109, 112, 47, 0]   // "/tmp/"

fn main() -> u8 {
    match sys_open(&PATH[0], 0x0201, 0x1A4) {   // O_WRONLY | O_CREAT, rw-r--r--
        Ok(fd) => fd_into_raw(fd) as u8,
        Err(e) => e.code as u8,
    }
}
