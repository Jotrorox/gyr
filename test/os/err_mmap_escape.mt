// mote: check --host macos-aarch64
// A mapped slice cannot outlive its Mmap (docs/os.md §9): returning the
// bytes of a map the function made is the return rule's error
// (docs/roots.md §3, S2) — the slice is rooted at the local, even when
// the map itself is leaked rather than unmapped.
use os.file
use os.mmap

fn contents(f: &file.File) -> &mapped [u8] {
    let m = mmap.map(f).unwrap()
    let b = mmap.bytes(&m)
    m.leak()
    // error@+1: cannot return a reference to local 'm' from 'contents': it ends when 'contents' returns
    b
}

fn main() -> u8 {
    let f = file.open("/etc/hosts").unwrap()
    let b = contents(&f)
    file.close(f).unwrap()
    b[0]
}
