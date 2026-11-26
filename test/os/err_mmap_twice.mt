// mote: check --host linux-aarch64
// An Mmap is affine (docs/os.md §9): unmapping it twice is the affine
// checker's error, not a second munmap of whatever is mapped there by
// then.
use os.file
use os.mmap

fn main() {
    let f = file.open("/etc/hostname").unwrap()
    let m = mmap.map(&f).unwrap()
    file.close(f).unwrap()
    mmap.unmap(m).unwrap()
    // error@+1: 'm' is used after it was consumed
    mmap.unmap(m).unwrap()
}
