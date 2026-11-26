// mote: check --host macos-aarch64
// A directory read with os.dir (docs/os.md §4.1): main makes a directory
// of this process's own under /tmp, three files and a subdirectory in it,
// reads it back with Dir (getdents64 on Linux, readdir on macOS: "." and
// ".." left out), and prints the names in order with what each is — the
// file system's order is its own, so main sorts them. Then it removes
// them all, the directory last; a Dir is affine and closed once. run.sh
// runs it on both AArch64 hosts.
use os.dir
use os.file
use os.signal
use os.stdio
use std.fmt
use std.str

struct Name {
    b: [u8; 16],
    n: usize,
    sub: bool,
}

fn less(a: &Name, b: &Name) -> bool {
    var i: usize = 0
    while i < a.n && i < b.n {
        if a.b[i] != b.b[i] {
            return a.b[i] < b.b[i]
        }
        i += 1
    }
    a.n < b.n
}

// root/name, written into p: its length.
fn join(p: &mut [u8; 80], root: &[u8], name: &[u8]) -> usize { fmt.write(p, "{}/{}", root, name).unwrap() }

fn touch(root: &[u8], name: &[u8]) {
    var p: [u8; 80] = [0; 80]
    let k = join(&mut p, root, name)
    var f = file.create(&p[0..k]).unwrap()
    file.write(&mut f, name).unwrap()
    file.close(f).unwrap()
}

fn rm(root: &[u8], name: &[u8]) {
    var p: [u8; 80] = [0; 80]
    let k = join(&mut p, root, name)
    file.remove(&p[0..k]).unwrap()
}

fn main() -> u8 {
    var root: [u8; 48] = [0; 48]
    let rn = fmt.write(&mut root, "/tmp/mote-os-dir-{}", signal.id()).unwrap()
    dir.create(&root[0..rn]).unwrap()
    touch(&root[0..rn], "pear")
    touch(&root[0..rn], "apple")
    touch(&root[0..rn], "fig")
    var p: [u8; 80] = [0; 80]
    let k = join(&mut p, &root[0..rn], "sub")
    dir.create(&p[0..k]).unwrap()

    var seen: [Name; 8] = [Name { b: [0; 16], n: 0, sub: false }; 8]
    var count: usize = 0
    var d = dir.open(&root[0..rn]).unwrap()
    var nb: [u8; 16] = [0; 16]
    while let Some(e) = dir.next(&mut d, &mut nb).unwrap() {
        if count < 8 {
            seen[count] = Name { b: nb, n: e.len, sub: match e.kind { dir.Kind.Dir => true, _ => false } }
            count += 1
        }
    }
    dir.close(d).unwrap()
    // insertion sort, by name
    var i: usize = 1
    while i < count {
        var j = i
        while j > 0 && less(&seen[j], &seen[j - 1]) {
            let t = seen[j]
            seen[j] = seen[j - 1]
            seen[j - 1] = t
            j -= 1
        }
        i += 1
    }
    var line: [u8; 64] = [0; 64]
    i = 0
    while i < count {
        let m = fmt.write(&mut line, "{} {}\n", if seen[i].sub { "dir " } else { "file" }, &seen[i].b[0..seen[i].n]).unwrap()
        stdio.out(&line[0..m])
        i += 1
    }
    // a directory that is not empty is not removed
    let busy = match dir.remove(&root[0..rn]) { Ok(_) => false, Err(_) => true }
    rm(&root[0..rn], "pear")
    rm(&root[0..rn], "apple")
    rm(&root[0..rn], "fig")
    dir.remove(&p[0..k]).unwrap()
    dir.remove(&root[0..rn]).unwrap()
    let gone = match dir.open(&root[0..rn]) {
        Ok(x) => {
            let _ = dir.close(x)
            false
        }
        Err(_) => true,
    }
    if count == 4 && busy && gone {
        stdio.out("dir: ok\n")
        0
    } else {
        stdio.out("dir: FAIL\n")
        1
    }
}
