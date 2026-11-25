// A path as the OS takes it (docs/os.md §2): its bytes and a NUL, which a
// Mote text does not have. Shared by every operating system's os.sys.

use hal.host.Errno

// The longest path, its NUL included (macOS's PATH_MAX; Linux's is 4096,
// and a longer one is refused here with EINVAL all the same).
pub const PATH_MAX: usize = 1024

pub struct CPath {
    bytes: [u8; 1024],
}

// path with a NUL after it: Err(EINVAL) when it holds a NUL or does not
// fit PATH_MAX.
pub fn cpath(path: &[u8]) -> Result<CPath, Errno> {
    var p = CPath { bytes: [0; 1024] }
    if path.len() >= PATH_MAX {
        return Err(Errno { code: 22 })
    }
    var i: usize = 0
    while i < path.len() {
        if path[i] == 0 {
            return Err(Errno { code: 22 })
        }
        p.bytes[i] = path[i]
        i += 1
    }
    Ok(p)
}

// The first byte, where the OS reads the path from.
pub fn first(p: &CPath) -> &u8 { &p.bytes[0] }
