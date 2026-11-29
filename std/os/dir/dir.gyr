// os.dir: directories (docs/os.md §4.1). A Dir is a directory being read,
// affine (close takes it); next gives its entries one at a time, each
// name copied into the caller's buffer, "." and ".." left out, in the
// order the file system keeps them (getdents64 on Linux, readdir on
// macOS). create and remove make and remove an empty directory.

use hal.host.Errno
use os.sys

pub affine struct Dir {
    s: sys.DirStream,
}

// What an entry is.
pub enum Kind { File, Dir, Link, Other }

// An entry: its name is buf[0..len] of the buffer next was given (cut to
// it), and what it is.
pub struct Entry {
    pub len: usize,
    pub kind: Kind,
}

// rwxr-xr-x: create's mode, before the process's umask.
pub const MODE: u32 = 0x1ED

// The directory at path, for reading.
pub fn open(path: &[u8]) -> Result<Dir, Errno> {
    let p = sys.cpath(path)?
    let s = sys.dir_open(sys.first(&p))?
    Ok(Dir { s: s })
}

fn kind_of(t: u8) -> Kind {
    if t == sys.DT_REG {
        Kind.File
    } else if t == sys.DT_DIR {
        Kind.Dir
    } else if t == sys.DT_LNK {
        Kind.Link
    } else {
        Kind.Other
    }
}

fn dots(name: &[u8], n: usize) -> bool { (n == 1 && name[0] == 46) || (n == 2 && name[0] == 46 && name[1] == 46) }

// The next entry, its name into name: None after the last.
pub fn next(d: &mut Dir, name: &mut [u8]) -> Result<Option<Entry>, Errno> {
    loop {
        match sys.dir_next(&mut d.s, name)? {
            Some(e) => {
                if !dots(name, e.len) {
                    return Ok(Some(Entry { len: e.len, kind: kind_of(e.kind) }))
                }
            }
            None => return Ok(None),
        }
    }
}

// Closes it. Its closer.
pub fn close(d: Dir) -> Result<(), Errno> {
    let Dir { s } = d
    sys.dir_close(s)
}

// A new, empty directory at path.
pub fn create(path: &[u8]) -> Result<(), Errno> {
    let p = sys.cpath(path)?
    sys.mkdir(sys.first(&p), MODE)
}

// Removes the empty directory at path.
pub fn remove(path: &[u8]) -> Result<(), Errno> {
    let p = sys.cpath(path)?
    sys.rmdir(sys.first(&p))
}
