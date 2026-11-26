// os.file: files (docs/os.md §4). A File owns its descriptor, an affine
// hal.host.Fd, so it is closed at most once: closing it twice, or using
// it after close, is a compile-time error. close is its closer
// (docs/async.md §7): a cancelled task's glue calls it. Reads and writes
// block the thread: a regular file is always ready, so the wake source
// has nothing to wait for.

use hal.host.{Errno, Fd, fd_raw}
use os.sys

// rw-r--r--: create's mode, before the process's umask.
pub const MODE: u32 = 0x1A4

pub affine struct File {
    fd: Fd,
}

// The file at path, for reading.
pub fn open(path: &[u8]) -> Result<File, Errno> { open_with(path, sys.O_RDONLY, 0) }

// The file at path, created, or emptied when it was there, for writing.
pub fn create(path: &[u8]) -> Result<File, Errno> {
    open_with(path, sys.O_WRONLY | sys.O_CREAT | sys.O_TRUNC, MODE)
}

// The file at path, created when it was not there, for writing at its end.
pub fn append(path: &[u8]) -> Result<File, Errno> {
    open_with(path, sys.O_WRONLY | sys.O_CREAT | sys.O_APPEND, MODE)
}

// The file at path with open(2)'s flags (os.sys's O_*) and the mode a file
// it creates gets. The descriptor is close-on-exec.
pub fn open_with(path: &[u8], flags: i32, mode: u32) -> Result<File, Errno> {
    let p = sys.cpath(path)?
    let fd = sys.open(sys.first(&p), flags, mode)?
    Ok(File { fd: fd })
}

// Reads at most buf.len() bytes at the file's position: Ok(0) at its end.
pub fn read(f: &mut File, buf: &mut [u8]) -> Result<usize, Errno> {
    loop {
        match sys.read(&f.fd, buf) {
            Ok(n) => return Ok(n),
            Err(e) => if e.code == sys.EINTR { continue } else { return Err(e) },
        }
    }
}

// Reads at most buf.len() bytes at offset, leaving the position alone.
pub fn read_at(f: &File, buf: &mut [u8], offset: u64) -> Result<usize, Errno> {
    loop {
        match sys.pread(&f.fd, buf, offset) {
            Ok(n) => return Ok(n),
            Err(e) => if e.code == sys.EINTR { continue } else { return Err(e) },
        }
    }
}

// Reads until buf is full or the file ends: the bytes read.
pub fn read_all(f: &mut File, buf: &mut [u8]) -> Result<usize, Errno> {
    var at: usize = 0
    while at < buf.len() {
        let n = read(f, &mut buf[at..buf.len()])?
        if n == 0 {
            break
        }
        at += n
    }
    Ok(at)
}

// Writes all of data at the file's position.
pub fn write(f: &mut File, data: &[u8]) -> Result<(), Errno> {
    var at: usize = 0
    while at < data.len() {
        match sys.write(&f.fd, &data[at..data.len()]) {
            Ok(n) => { at += n }
            Err(e) => if e.code == sys.EINTR { continue } else { return Err(e) },
        }
    }
    Ok(())
}

// What was written reaches the disk.
pub fn sync(f: &File) -> Result<(), Errno> { sys.fsync(&f.fd) }

// The file's size in bytes (fstat).
pub fn size(f: &File) -> Result<u64, Errno> { sys.file_size(&f.fd) }

// The descriptor, borrowed (os.mmap maps it).
pub fn fd(f: &File) -> &Fd { &f.fd }

// The descriptor's number, for the OS (os.process gives it to a child).
pub fn raw(f: &File) -> i32 { fd_raw(&f.fd) }

// A File of a descriptor the program owns (os.process's pipe ends).
pub fn of_fd(fd: Fd) -> File { File { fd: fd } }

// Closes the file. Its closer.
pub fn close(f: File) -> Result<(), Errno> {
    let File { fd } = f
    sys.close(fd)
}

// Removes the name path.
pub fn remove(path: &[u8]) -> Result<(), Errno> {
    let p = sys.cpath(path)?
    sys.unlink(sys.first(&p))
}
