// mote: check
// os.mmap (docs/os.md §9): a file mapped read-only is the bytes written;
// a copy-on-write map is writable and leaves the file as it was; a
// read-only map has no writable bytes. Run by ../../run.sh through `mote
// test`, on each host.
use os.file
use os.mmap
use os.signal
use std.fmt
use std.str

fn make(p: &mut [u8; 48], what: &[u8], data: &[u8]) -> usize {
    let n = fmt.write(p, "/tmp/mote-os-{}-{}", what, signal.id()).unwrap()
    var f = file.create(&p[0..n]).unwrap()
    file.write(&mut f, data).unwrap()
    file.close(f).unwrap()
    n
}

#[test]
fn a_map_is_the_file() {
    var p: [u8; 48] = [0; 48]
    let n = make(&mut p, "map", "bytes on disk")
    let f = file.open(&p[0..n]).unwrap()
    let m = mmap.map(&f).unwrap()
    file.close(f).unwrap()
    assert(str.eq(mmap.bytes(&m), "bytes on disk"))
    assert(mmap.bytes(&m)[6] == 111)
    mmap.unmap(m).unwrap()
    file.remove(&p[0..n]).unwrap()
}

#[test]
fn copy_on_write_is_this_process_s() {
    var p: [u8; 48] = [0; 48]
    let n = make(&mut p, "cow", "abc")
    let f = file.open(&p[0..n]).unwrap()
    var m = mmap.map_copy(&f).unwrap()
    file.close(f).unwrap()
    match mmap.bytes_mut(&mut m) {
        Some(w) => {
            w[1] = 66
        }
        None => assert(false),
    }
    assert(str.eq(mmap.bytes(&m), "aBc"))
    mmap.unmap(m).unwrap()
    var g = file.open(&p[0..n]).unwrap()
    var b: [u8; 8] = [0; 8]
    let k = file.read_all(&mut g, &mut b).unwrap()
    file.close(g).unwrap()
    assert(str.eq(&b[0..k], "abc"))
    file.remove(&p[0..n]).unwrap()
}

#[test]
fn a_read_only_map_is_not_writable() {
    var p: [u8; 48] = [0; 48]
    let n = make(&mut p, "ro", "x")
    let f = file.open(&p[0..n]).unwrap()
    var m = mmap.map(&f).unwrap()
    file.close(f).unwrap()
    assert(mmap.bytes_mut(&mut m).is_none())
    mmap.unmap(m).unwrap()
    file.remove(&p[0..n]).unwrap()
}
