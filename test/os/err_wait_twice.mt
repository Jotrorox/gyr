// mote: check --host linux-aarch64
// A Child is affine (docs/os.md §6): it is waited for once, so a second
// wait — for a process id the kernel may have given another process by
// then — is the affine checker's error.
use os.process

fn main() {
    let c = process.start(&process.command("/bin/true")).unwrap()
    let _ = process.wait(c)
    // error@+1: 'c' is used after it was consumed
    let _ = process.wait(c)
}
