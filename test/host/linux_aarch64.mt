// mote: check --std ../../std --host linux-aarch64 --manifest
// The Linux AArch64 host manifest (docs/host.md): AAPCS64, 4 KB page,
// ELF64 static|dynamic, raw syscall boundary, signals, wake io_uring|epoll,
// clone3 + tpidr_el0, and the Linux AArch64 syscall table.
fn main() {}
