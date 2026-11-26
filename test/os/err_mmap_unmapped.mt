// mote: check --host linux-aarch64
// A mapped slice is rooted at its Mmap, interior (docs/os.md §9,
// docs/roots.md §5): unmap takes the Mmap by value, a move, which ends the
// references into it, so a read through the slice after the unmap — of
// memory no longer mapped — is root inference's error at compile time.
use os.file
use os.mmap

fn main() -> u8 {
    let f = file.open("/etc/hostname").unwrap()
    let m = mmap.map(&f).unwrap()
    file.close(f).unwrap()
    let b = mmap.bytes(&m)
    let first = b[0]
    mmap.unmap(m).unwrap()
    // error@+1: 'b' is used after local 'm' was moved on line 15, which ends the references into it
    first + b[1]
}
