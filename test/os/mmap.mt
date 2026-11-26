// mote: check --host macos-aarch64
// A file written and read back through Mmap (docs/os.md §9): written with
// os.file, mapped read-only and its bytes compared with what was written,
// then mapped copy-on-write and changed through bytes_mut, which changes
// the map and not the file (a second read-only map still shows the old
// bytes). Every map is unmapped, every file closed; an empty file maps
// to an empty slice. run.sh runs it on both AArch64 hosts.
use os.file
use os.mmap
use os.signal
use os.stdio
use std.fmt
use std.str

fn main() -> u8 {
    var pb: [u8; 48] = [0; 48]   // a name of this process's own
    let pn = fmt.write(&mut pb, "/tmp/mote-os-mmap-{}", signal.id()).unwrap()
    let path = &pb[0..pn]
    var f = file.create(path).unwrap()
    file.write(&mut f, "one line, mapped\n").unwrap()
    file.close(f).unwrap()

    let g = file.open(path).unwrap()
    var m = mmap.map(&g).unwrap()
    file.close(g).unwrap()   // the map outlives the descriptor
    let b = mmap.bytes(&m)
    stdio.out("read-only: ")
    stdio.out(b)
    let same = str.eq(b, "one line, mapped\n") && mmap.len(&m) == 17
    let ro_writable = match mmap.bytes_mut(&mut m) { Some(_) => true, None => false }
    mmap.unmap(m).unwrap()

    let h = file.open(path).unwrap()
    var c = mmap.map_copy(&h).unwrap()
    let k = mmap.map(&h).unwrap()
    file.close(h).unwrap()
    match mmap.bytes_mut(&mut c) {
        Some(w) => {
            w[0] = 79   // 'O'
            w[4] = 76   // 'L'
        }
        None => {}
    }
    stdio.out("copy-on-write: ")
    stdio.out(mmap.bytes(&c))
    stdio.out("the file: ")
    stdio.out(mmap.bytes(&k))
    mmap.unmap(c).unwrap()
    mmap.unmap(k).unwrap()

    let e = file.create(path).unwrap()   // emptied: an empty map
    let z = mmap.map(&e).unwrap()
    let empty = mmap.len(&z) == 0 && mmap.bytes(&z).len() == 0
    mmap.unmap(z).unwrap()
    file.close(e).unwrap()
    file.remove(path).unwrap()
    if same && !ro_writable && empty {
        stdio.out("mmap: ok\n")
        0
    } else {
        stdio.out("mmap: FAIL\n")
        1
    }
}
