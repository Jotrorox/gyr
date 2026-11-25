// mote: build --host linux-x86_64 --check-roots -o /dev/null
// --check-roots is the AArch64 hosts' (docs/host.md §13): the x86-64
// backend has no root checks or guard pages yet, and says so rather than
// building an image without them.
fn main() {}
