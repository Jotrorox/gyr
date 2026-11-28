// std.gpu on Linux: a frame's fence is waited for on the spot
// (docs/gpu.md §5.5). macOS's wait thread is not possible here: a Linux
// program that imports (libvulkan) is refused a #[thread] fn, since glibc's
// loader keeps main's thread control block in the register Mote's thread
// runtime uses for a thread's block (docs/host.md §19.1); and Vulkan's own
// way to a file descriptor the wake source could await,
// VK_KHR_external_fence_fd, is reached only through a function pointer
// from vkGetDeviceProcAddr, which Mote does not call (docs/cabi.md §2).
// The executor's other tasks wait during the frame's wait.

use gpu.vulkan as backend

pub struct Waiter {
    n: u8,
}

fn waiter() -> Waiter { Waiter { n: 0 } }

async fn wait(w: &mut Waiter, device: u64, fence: u64) {
    let _ = w
    let _ = backend.wait_fence(device, fence)
}

fn wait_here(w: &mut Waiter, device: u64, fence: u64) {
    let _ = w
    let _ = backend.wait_fence(device, fence)
}

fn stop(w: Waiter) {
    let _ = w
}
