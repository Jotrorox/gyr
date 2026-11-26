// os.mmap: a file mapped into memory (docs/os.md §9). An Mmap owns its
// mapping and is affine: unmap takes it by value, so a mapping is unmapped
// at most once. Its bytes are a slice in the mapped space, `&mapped [u8]`,
// which a function taking `&[u8]` takes as any slice: the slice is rooted
// at the Mmap it came from, interior (hal.host.view), so it cannot be
// stored where it would outlive the Mmap, and unmap — a move of the Mmap —
// ends it: a read through it after the unmap is root inference's error at
// compile time (docs/roots.md §5), not a fault at run time.
//
//     var f = file.open("data.bin")?
//     let m = mmap.map(&f)?
//     let b = mmap.bytes(&m)           // &mapped [u8], the whole file
//     ...
//     mmap.unmap(m)?                   // b is gone with it
//
// A map is private: map's is read-only; map_copy's is copy-on-write, its
// bytes writable through bytes_mut, and what is written stays in this
// process (the file does not change). The file may be closed once it is
// mapped. An empty file maps to an empty slice, with no mapping.

use hal.host
use hal.host.Errno
use os.file
use os.sys

pub affine struct Mmap {
    addr: usize,
    len: usize,
    writable: bool,
}

fn map_with(f: &file.File, writable: bool) -> Result<Mmap, Errno> {
    let len = file.size(f)? as usize
    if len == 0 {
        return Ok(Mmap { addr: 0, len: 0, writable: writable })
    }
    let addr = sys.map(file.fd(f), len, writable)?
    Ok(Mmap { addr: addr, len: len, writable: writable })
}

// The whole file f is open on, read-only.
pub fn map(f: &file.File) -> Result<Mmap, Errno> { map_with(f, false) }

// The whole file, copy-on-write: writable, and what is written is this
// process's alone.
pub fn map_copy(f: &file.File) -> Result<Mmap, Errno> { map_with(f, true) }

// The mapped bytes.
pub fn bytes(m: &Mmap) -> &mapped [u8] { host.view(m, m.addr, m.len) }

// The mapped bytes, writable: a copy-on-write map's; None for a read-only
// one, whose pages would fault.
pub fn bytes_mut(m: &mut Mmap) -> Option<&mut mapped [u8]> {
    if !m.writable {
        return None
    }
    let a = m.addr
    let n = m.len
    Some(host.view_mut(m, a, n))
}

// How many bytes are mapped.
pub fn len(m: &Mmap) -> usize { m.len }

// Unmaps it: the slices of it end here.
pub fn unmap(m: Mmap) -> Result<(), Errno> {
    let Mmap { addr, len, writable } = m
    if len == 0 {
        return Ok(())
    }
    sys.unmap(addr, len)
}
