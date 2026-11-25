// mote: check
// os.file (docs/os.md §4): a file created, written, read back whole and
// at an offset, appended to, and removed; a path holding a NUL refused;
// a file that is not there. Run by ../../run.sh through `mote test`.
use os.file
use std.str

const PATH: [u8; 22] = "/tmp/mote-os-files.txt"

#[test]
fn written_and_read_back() {
    var f = file.create(&PATH).unwrap()
    file.write(&mut f, "hello, ").unwrap()
    file.write(&mut f, "file\n").unwrap()
    file.close(f).unwrap()
    var g = file.open(&PATH).unwrap()
    var b: [u8; 32] = [0; 32]
    let n = file.read_all(&mut g, &mut b).unwrap()
    assert(str.eq(&b[0..n], "hello, file\n"))
    var c: [u8; 4] = [0; 4]
    let k = file.read_at(&g, &mut c, 7).unwrap()
    assert(str.eq(&c[0..k], "file"))
    file.close(g).unwrap()
    var a = file.append(&PATH).unwrap()
    file.write(&mut a, "more\n").unwrap()
    file.close(a).unwrap()
    var h = file.open(&PATH).unwrap()
    let m = file.read_all(&mut h, &mut b).unwrap()
    assert(str.eq(&b[0..m], "hello, file\nmore\n"))
    file.close(h).unwrap()
    file.remove(&PATH).unwrap()
}

#[test]
fn a_missing_file_is_enoent() {
    match file.open("/tmp/mote-os-no-such-file") {
        Ok(f) => {
            file.close(f).unwrap()
            assert(false)
        }
        Err(e) => assert(e.code == 2),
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
        Err(e) => assert(e.code == 22),
    }
}
