// mote: check
// os.dir (docs/os.md §4.1): a directory made, read (its one file, "."
// and ".." left out), refused while it holds a file, removed; a directory
// that is not there, and a file opened as one. Run by ../../run.sh
// through `mote test`, on each host.
use os.dir
use os.file
use os.signal
use os.sys
use std.fmt
use std.str

#[test]
fn made_read_and_removed() {
    var root: [u8; 48] = [0; 48]
    let rn = fmt.write(&mut root, "mote-os-tdir-{}", signal.id()).unwrap()
    dir.create(&root[0..rn]).unwrap()
    var p: [u8; 64] = [0; 64]
    let pn = fmt.write(&mut p, "{}/only", &root[0..rn]).unwrap()
    let f = file.create(&p[0..pn]).unwrap()
    file.close(f).unwrap()
    var d = dir.open(&root[0..rn]).unwrap()
    var name: [u8; 8] = [0; 8]
    let e = dir.next(&mut d, &mut name).unwrap().unwrap()
    assert(str.eq(&name[0..e.len], "only"))
    match e.kind {
        dir.Kind.File => {}
        _ => assert(false),
    }
    assert(dir.next(&mut d, &mut name).unwrap().is_none())
    dir.close(d).unwrap()
    match dir.remove(&root[0..rn]) {
        Ok(_) => assert(false),
        Err(x) => assert(x.code == sys.ENOTEMPTY),
    }
    file.remove(&p[0..pn]).unwrap()
    dir.remove(&root[0..rn]).unwrap()
}

#[test]
fn a_missing_directory_is_enoent() {
    match dir.open("mote-os-no-such-dir") {
        Ok(d) => {
            dir.close(d).unwrap()
            assert(false)
        }
        Err(e) => assert(e.code == sys.ENOENT),
    }
}

#[test]
fn a_file_is_not_a_directory() {
    match dir.open("C:\\Windows\\System32\\cmd.exe") {
        Ok(d) => {
            dir.close(d).unwrap()
            assert(false)
        }
        Err(e) => assert(e.code == sys.ENOTDIR),
    }
}

#[test]
fn a_directory_made_twice_is_eexist() {
    match dir.create("C:\\Windows") {
        Ok(_) => assert(false),
        Err(e) => assert(e.code == sys.EEXIST),
    }
}
