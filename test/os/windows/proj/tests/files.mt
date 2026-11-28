// mote: check
// os.file (docs/os.md §4): a file created, written, read back whole and
// at an offset, appended to, and removed; a path holding a NUL refused;
// a file that is not there; its size, a read at its end, a sync. Run
// by ../../run.sh through `mote test`, on each host.
use os.file
use os.signal
use os.sys
use std.fmt
use std.str

// A path of this process's own in the run's directory: its length in p.
fn tmp(p: &mut [u8; 48], what: &[u8]) -> usize { fmt.write(p, "mote-os-{}-{}", what, signal.id()).unwrap() }

#[test]
fn written_and_read_back() {
    var pb: [u8; 48] = [0; 48]
    let pn = tmp(&mut pb, "files")
    let path = &pb[0..pn]
    var f = file.create(path).unwrap()
    file.write(&mut f, "hello, ").unwrap()
    file.write(&mut f, "file\n").unwrap()
    file.close(f).unwrap()
    var g = file.open(path).unwrap()
    var b: [u8; 32] = [0; 32]
    let n = file.read_all(&mut g, &mut b).unwrap()
    assert(str.eq(&b[0..n], "hello, file\n"))
    var c: [u8; 4] = [0; 4]
    let k = file.read_at(&g, &mut c, 7).unwrap()
    assert(str.eq(&c[0..k], "file"))
    file.close(g).unwrap()
    var a = file.append(path).unwrap()
    file.write(&mut a, "more\n").unwrap()
    file.close(a).unwrap()
    var h = file.open(path).unwrap()
    let m = file.read_all(&mut h, &mut b).unwrap()
    assert(str.eq(&b[0..m], "hello, file\nmore\n"))
    file.close(h).unwrap()
    file.remove(path).unwrap()
}

#[test]
fn a_missing_file_is_enoent() {
    match file.open("mote-os-no-such-file") {
        Ok(f) => {
            file.close(f).unwrap()
            assert(false)
        }
        Err(e) => assert(e.code == sys.ENOENT),
    }
}

#[test]
fn a_path_with_a_nul_is_einval() {
    let bad: [u8; 3] = [97, 0, 98]
    match file.create(&bad) {
        Ok(f) => {
            file.close(f).unwrap()
            assert(false)
        }
        Err(e) => assert(e.code == sys.EINVAL),
    }
}

#[test]
fn its_size_and_a_read_at_its_end() {
    var pb: [u8; 48] = [0; 48]
    let pn = tmp(&mut pb, "size")
    var f = file.create(&pb[0..pn]).unwrap()
    file.write(&mut f, "0123456789").unwrap()
    file.sync(&f).unwrap()
    assert(file.size(&f).unwrap() == 10)
    file.close(f).unwrap()
    let g = file.open(&pb[0..pn]).unwrap()
    var b: [u8; 8] = [0; 8]
    assert(file.read_at(&g, &mut b, 10).unwrap() == 0)
    assert(file.read_at(&g, &mut b, 8).unwrap() == 2 && b[0] == 56)
    file.close(g).unwrap()
    file.remove(&pb[0..pn]).unwrap()
    match file.remove(&pb[0..pn]) {
        Ok(_) => assert(false),
        Err(e) => assert(e.code == sys.ENOENT),
    }
}

#[test]
fn a_directory_is_not_written() {
    match file.create("C:\\Windows") {
        Ok(f) => {
            file.close(f).unwrap()
            assert(false)
        }
        Err(e) => assert(e.code == sys.EISDIR),
    }
}
