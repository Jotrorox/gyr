// mote: build --host macos-aarch64 -o /dev/null
// A program that calls the Vulkan loader through std.gpu and names no
// Vulkan library in [c] shared is refused before it is linked, with the
// fix (docs/gpu.md §5.1): dyld would stop it before main.
use gpu

fn main() -> u8 {
    match gpu.open_compute() {
        Ok(g) => {
            g.close()
            0
        }
        Err(_) => 1,
    }
}
